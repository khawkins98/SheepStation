# SheepShaver Runtime Diagnostics

## Startup optimization receipts

Configuration is not proof that an optimization ran. These ordinary log receipts
help distinguish policy, guard admission and actual use without extra diagnostic flags:

| Feature | Policy / reach | Actual effect or limitation |
|---|---|---|
| Disk First Aid completion | `[REPAIR] policy confirm=...` on the tick thread; `[REPAIR] observed ... button=... confirmable=...` on the first identified repair dialog of a boot | Existing `identified`, `Return sent`, `confirmed` and `giving up` lines trace the input sequence. `confirmed` means the detector no longer finds the alert after sending Return; it does not independently prove disk health. No observed repair is not evidence that a disk check occurred. `NS_REPAIR_DEBUG=1` adds bounded rejection reasons and heartbeats. |
| Fast AppleTalk | `[AppleTalk] policy enabled=... hook=aarch64-compile guard=exact-code` | `fast startup enabled` means the exact 500 ms timer instruction was patched to 50 ms. The `summary` at READY and ordinary exit reports compile probes, signature matches, applied/already-fast/refused counts, and `signature-not-seen`, `guard-refused`, `disabled` or `hook-not-reached` as applicable. These are compile-hook counts, not guest request counts or timing measurements. A missing summary is UNPRINTED; Force Stop can bypass the exit report. |
| Installer PSN publish ([#3245](https://github.com/khawkins98/NewSheep/issues/3245)) | `[INSTALL-PSN-FIX] policy enabled=... source=default\|env hook=aarch64-compile guard=exact-17-words` | `applied pc=... frame=... old_bne=... old_beq=...` means the 9.2.2 installer's PSLaunchFile was patched before its exit block compiled. The `summary` at READY and ordinary exit reports compile probes, applied/already-patched/refused counts and a `page_end_prefix` count (see below) with `applied`, `already-patched`, `guard-refused`, `page-cut`, `signature-not-seen`, `disabled` or `hook-not-reached`. A summary without `applied` or `already-patched` means the fix was not live in that run. Compile-hook counts, not race outcomes. |
| JIT content reuse | `[JIT-CONTENT-REUSE] requested=... effective=...` | The exit `reuse_hit` count establishes reuse. `capture-scope-excluded reason=low-memory-alias` says the active memory mode cannot create captures through this older contract; `capture_refused_by_reason scope=...` aggregates refusals. Configured-on alone does not establish savings. |
| ROM/arena/RAM jump caches | `[JIT-ILOOKUP]` / `[JIT-ILOOKUP-ARENA]` / `[JIT-ILOOKUP-RAM]` policy | Exit `hits`, `ram_src_hits`, `bcctr_hits`, the RAM-target `hits`, `hits_ir0` and `miss_<reason>`, and refusal counts establish the paths used. |
| JIT dispatch fast path | `[JIT-FASTPATH] when=exit state=...`; ` fastpath=OFF(<bits>)` on `[HB]` lines | `state=OFF` means an armed dispatch observer held the mask and every block returned to the C dispatcher. The run is valid but slower than the product. See [JIT fast path](#jit-fast-path-is-this-run-slowed-by-a-diagnostic). |
| Direct ATA/MMIO sites | `[MMIO-SITE-DIRECT]` | `hits` and `misses` in the exit summary establish use; early flush summaries can legitimately say `armed=0` before sites are compiled. |
| MMIO hot-site patching | `[MMIO-SITE-PATCH] policy=reach\|legacy` (`NS_JIT_MMIO_PATCH_REACH`, default reach), `raw_load=on\|off` (`NS_JIT_MMIO_PATCH_RAW_LOAD`, default on), `site_id=on\|off` (`NS_JIT_MMIO_SITE_ID`, default on; exit `[MMIO-SITE-ID]`) | The exit line buckets every JIT device fault: `unpatched=` is how many paid the host-fault path and the reason fields say why. Read it beside `[MMIO] dev-ata ... jit_faults=` before comparing runs. See [MMIO hot-site patching](#mmio-hot-site-patching-did-device-accesses-stay-on-the-fault-path). |
| Boot device selection | `[DISK-BOOTDEV] ... /chosen bootpath ...` | Establishes the published boot-device path, not a measured reduction in boot time. |
| System architecture & XLATE ([#2871](https://github.com/khawkins98/NewSheep/issues/2871)) | `[ARCHITECTURE] architecture=coherent|newclassic source=...`, `[XLATE] REQUESTED / ARMED / REPORT` | `NS_ARCHITECTURE` (`coherent` default; `routed` retired in Phase C) enables `NS_M18_XLATE=1` at the NATMEM_EMU seam. Configured arming alone does not prove active translation; check `[XLATE] ARMED` and `[XLATE] REPORT`. |
| Guest VM policy ([#3451](https://github.com/khawkins98/NewSheep/issues/3451)) | `[VM-STATE] policy=guest-controlled|hybrid source=...`, `[VM-STATE] state=...` | `NS_M18_GUEST_VM_OFF` unset defaults to `guest-controlled` inside Coherent VM-on's scope (exact v02.28, Coherent/XLATE, base-zero 128/256/512 MiB, real NK) and `hybrid` elsewhere; `=1` pins hybrid VM-off (`[VM-STATE] decision=declined` when the disk asks for VM). |
| Compact DR=0 keep tail ([#3174](https://github.com/khawkins98/NewSheep/issues/3174)) | `[DR0-KEEP-COMPACT] armed=0|1`, `[DR0-KEEP-COMPACT] REPORT` | `NS_JIT_DR0_KEEP_COMPACT` defaults ON (`1`; literal `0` opts out); non-arena blocks with no armed lane replace the 14-instruction legacy DR=0 tail on fast hits (`sites=`, `refused_arena=`, `refused_lane=`). Compile-time site counts only. |
| Block-level W12 MSR hoist ([#3174](https://github.com/khawkins98/NewSheep/issues/3174)) | `[XL-MSR-HOIST] armed=0|1`, `[XL-MSR-HOIST] REPORT` | `NS_JIT_MSR_HOIST` defaults ON (`1`; literal `0` opts out); blocks with `>= 2` memory ops hoist `PPCR_MSR` into `W12` once after entry polls (`blocks=`, `sites_saved=`, `reloads=`, `refused=`). Compile-time counts only. |

Fast AppleTalk preserves the authentic retry/completion chain and can miss slow
real routers; `fastappletalk false` restores Apple's cadence. The matcher
recognizes the legacy entry and shared timer setup; application and refusal
receipts identify `site=legacy-entry` or `site=shared-timer` and the run-local PC.
Neither is a fixed-address patch. `write-view mismatch` means the ordinary
writer did not resolve to the matched fetch bytes (or named MMIO), so no patch
was applied. The signature is guest-code specific, so `signature-not-seen`
cannot distinguish a different Open
Transport build, a different startup path, or a signature split across compile
boundaries. Do not widen the match merely to make a receipt appear.

### Installer PSN publish (`NS_NW_INSTALLER_PSN_FIX`, [#3245](https://github.com/khawkins98/NewSheep/issues/3245))

Mac OS Install on the universal 9.2.2 ISO launches each helper program (Drive Setup, then
CleanupApp, in the same routine) and polls for it. It copies the new process serial number to its
caller only if it saw the helper alive with non-zero active time; if the helper has already quit,
it reports success after 600 ticks without the copy, and the Integrated Installation plug-in then
waits forever for the wrong helper to exit. The screen stays at "Updating Apple hard disk
drivers" and Apple Software Restore never starts. The helper that loses has been Drive Setup on a
quiet host and CleanupApp under a work-paced clock ([#3245](https://github.com/khawkins98/NewSheep/issues/3245)). How often
the race is lost depends on guest work per tick: about 1 in 100 on slow or loaded runs, 4 of 6 on a
quiet host in November 2026. The legacy JIT compile hook matches the 17 words of
that loop exit at a block entry (`ppc-installer-psn-fix.hpp`) and replaces the two branches that
skip the copy with `nop`, so the PSN `LaunchApplication` returned is published on every exit. When
the race is lost the installer still waits out its own 600-tick timer.

It is on by default; `NS_NW_INSTALLER_PSN_FIX=0` restores Apple's code for a stock control, and
`NS_E2E_INSTALL_PSN_FIX=0|1` forwards an arm through the packaged install runner. The install
runners fail an otherwise passing install whose installer boot has no applied receipt;
`NS_E2E_INSTALL_PSN_FIX_CHECK=0` opts out
([verdicts](../e2e/README.md#native-newworld-iso-install-gate)). Refusals write
nothing: `target-state` (one target is neither Apple's branch nor `nop`, or only one is `nop`),
`write-view-mismatch` (the ordinary writer does not resolve to the fetched bytes, or MMIO) and
`unfetchable` (under XLATE the words cross a 4 KiB page after at least four matched; summary
`page-cut`). The hook does not run in
interpreter-only lanes (`NS_USE_JIT=0`, XLATE decode-cache PCs, the ijit after a guest VM
publish), and it does not flush the interpreter decode cache. Ledger: POKE-LEDGER row 127.

Page cuts. Under XLATE a compile reads one 4 KiB page, and the hook does not read the next one.
The 68 bytes cross a page at 16 of the 1024 word-aligned page offsets (0xfc0 to 0xffc). With four
or more words matched before the page end the hook refuses as above. With one to three (page
offsets 0xff4, 0xff8, 0xffc: every word on the page matched, then the fetch failed) it prints no
line and changes no status; it adds one to the summary's `page_end_prefix=`. The minimum is one
word, the anchor `extsh r0,r31` at the block entry, so every short placement is counted; ordinary
code that starts with that word in the last word of a page counts too, which is why it is a
count and not a refusal or a per-event line. A non-zero `page_end_prefix` on an install whose
status is `signature-not-seen` means the installer's code may be split across a page on that
layout, and the patch would not have applied. The remedy, a next-page read kept unmerged because it
runs on ordinary guest code and sets the guest page table's referenced bit, is on branch
`fix/3245-installer-patch-page-span`. Earlier installs landed at page offsets 0x3c4, 0x3b4 and
0x724. The [two-disc experiment](../../docs/dev/OS93-GUEST-INSTALLER.md#limits) at 256 MiB also
saw offset 0xfc4 with the Rage 128 profile. The hook refused after 15 words and Mac OS Install
stayed at the driver update. Check the actual summary even at the default memory size.

Which installers it reaches. The 17-word signature was searched for in installer images as plain
files (no mount, no boot) on 2026-11-22:

| Image | Signature copies on disc | Live install with the patch |
|---|---:|---|
| Mac OS 9.2.2 universal (asset `iso-922`) | 2 | Tested: 0 stalls of 6 with it on, 4 of 6 off; one full lifecycle |
| Mac OS 9.2.1 (asset `iso-921`) | 1 | UNMEASURED |
| Mac OS 9.1 (US) | 2 | UNMEASURED |
| Mac OS 9.0.4 (US) | 3 | UNMEASURED |
| Mac OS 8.6 | 0 | Not applicable: the routine is absent |

Translated and machine-specific Mac OS 9 images are UNMEASURED. The signature holds only
instruction words (no text, no absolute addresses), so a build that compiles `PSLaunchFile`
identically matches whatever its language; one that does not is left untouched and reports
`status=signature-not-seen`. Do not loosen the signature to reach another build: extract and pin
that build's own words.

## SheepSSL HTTPS bridge (`sheepssl`, `NS_SHEEPSSL`, [#3725](https://github.com/khawkins98/NewSheep/issues/3725))

SheepSSL lets the guest's 2001-era browsers (Navigator 4.77, IE5; SSL 3.0 only, no SNI) open
real `https://` URLs. slirp hands each guest TCP connection to port 443 to an in-emulator bridge,
which answers the legacy handshake with a certificate from a per-host local CA, fetches the site
through Network.framework with macOS system trust, and relays plain HTTP. Design and
measurements: [`docs/dev/SHEEPSSL-BRIDGE-SPIKE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/dev/SHEEPSSL-BRIDGE-SPIKE.md).

**Availability.** Only in builds configured `--with-sheepssl` (see
[`src/sheepssl/README.md`](../src/sheepssl/README.md)), only with the slirp backend
(Internet (NAT), `ether slirp`). The `sheepssl` pref is `on`, `off` or `auto`; unset means
`auto`, and `true`/`false` are accepted for `on`/`off`. `auto` means the build's product default,
`SHEEPSSL_PRODUCT_DEFAULT_ON` in `src/sheepssl/sheepssl.h`, which is **on** (`1`, `#3757`).
`NS_SHEEPSSL=1|on|true|yes`, `0|off|false|no` or `auto` takes precedence over the pref; `auto`
there means the product default, whatever the pref says. Any other value of either is ignored
as if unset (`env=refused`, `pref=refused`). The pref has no registered default, so a prefs file
the emulator saves records `sheepssl` only when someone set it: a later change of the product
default reaches every Mac whose user never chose ([#3757](https://github.com/khawkins98/NewSheep/issues/3757)). `NS_SHEEPSSL_DIR` replaces the per-host state directory
(`~/Library/Application Support/SheepStation/sheepssl`, from the account's home, not `$HOME`) for
tests; it holds the CA key, the shared leaf key and the CA certificate. The bridge refuses a
state directory that is a symlink, is owned by another account, or has any group or other
permission bit (`init-failed detail=state-dir:not-owner|mode-not-0700|not-a-directory:...`), and
a stored CA certificate that does not match the stored CA key (`detail=pki:CA certificate does
not match its key...`). It never replaces an existing CA silently.

**Scope.** Only legacy clients are answered locally: an SSLv2-format hello, or an SSL 3.0, TLS
1.0 or TLS 1.1 hello with no SNI and no `supported_versions` entry of TLS 1.2 or later. Any other
connection to port 443 (a modern TLS client with its own trust store, such as Classilla or the
Crypto Ancienne tools, a hello the bridge cannot parse, non-TLS bytes, or 10 s of silence) is
relayed unread to the original address, exactly as slirp alone would connect it
(`outcome=plain-relay why=modern-tls|not-tls|silent`).

**Witness.** Exactly one line per `EtherInit`:

```
[SHEEPSSL] state=on reason=default(auto) source=default(auto) backend=slirp ca_url=http://10.0.2.2:4430/sheepssl-ca.crt max_conns=32 handshake_idle_s=300 stall_s=300
[SHEEPSSL] state=off reason=pref-off source=pref backend=slirp
```

`source=` names what decided: `env`, `pref` or `default(auto)`. `reason=` repeats it when on;
when off it is `env-off`, `pref-off`, `default-off(auto)`, `network-off`, `backend-not-slirp` or
`init-failed` (with `detail=`). A build without `--with-sheepssl` prints **no** `[SHEEPSSL]`
line and ignores the pref and `NS_SHEEPSSL` entirely, so its boot log and behaviour are exactly
as before SheepSSL. `state=on` follows a `[SHEEPSSL] pki_ready` line.

**Per-connection lines:** `conn=N attach route=tls|ca dst= names= live=` from the slirp
hand-off; `client_hello legacy_version= sslv2_format= ciphers= session_id_len= sni= supported_max=
scope=bridge|relay`; `leaf_names=`; `local_handshake=ok ... resumed= handshake_ms=`;
`request="GET example.com /first/..." host= host_in_leaf= request_seq=` (plus
`host_from=dns` when the request had no `Host` and the destination had exactly one resolved
name, or `host_field=invalid` with `upstream=failed ... reason=bad-host` when the `Host` was
not a plain host name); `upstream=retry` (at most twice, transport failures only), `upstream=verified|failed ...
upstream_bytes_to_guest=0`; `outcome=relayed|host-changed|request-refused|plain-relay|closed-before-hello|...`;
`session_cache store|lookup`; and `plain_request="GET 10.0.2.2 /sheepssl-ca.crt" served=ca-der|index|not-found`
from the CA page. They are budgeted: 4,000 lines per guest generation, then one
`log_budget_exhausted` line. Lifecycle lines (`restart generation=`, `stop closed=`) are not
budgeted.

**Privacy** (decided 2026-12-04). By default a decrypted request is logged as its method, its
site and the **first** path segment only: `GET example.com /account/...`, with `/` for the root.
A later segment becomes `/...`; a percent-encoded slash (`%2F`) counts as a segment break; `;`
and `=` cut the segment too (`/x;jsessionid=...` logs as `/x...`); a first
segment longer than 16 bytes keeps 16 and then `...` (real first segments such as `wp-content`
are shorter, and a longer one is usually an identifier). No query, query length, hash or header
is logged, because paths and queries carry secrets (`/reset/<token>`). `NS_SHEEPSSL_LOG_URLS=1`
logs the whole request line (`request_line="..."`, the spike's format) and the CA page's
`user_agent=`; use it only for local diagnosis and do not post such a log.

**Test-only trust anchors (`NS_SHEEPSSL_TEST_ANCHORS`, [#3757](https://github.com/khawkins98/NewSheep/issues/3757)).** Not a user setting. For the
qualification lane's local fixture only: a PEM file whose certificates become the **only** trust
anchors when the bridge verifies an upstream name ending in the label `.localhost`
(case-insensitive, one trailing dot ignored; bare `localhost`, `xlocalhost` and
`localhost.evil.com` are out of scope). The anchors are set on that one `SecTrust` evaluation
(`SecTrustSetAnchorCertificates` plus `SecTrustSetAnchorCertificatesOnly`); no keychain or trust
setting is ever changed, and every other name, example.com included, keeps plain macOS system
trust with the variable set. What keeps the anchors from vouching for a real site is that
scoping plus "anchors only": a name outside `*.localhost` never sees them, and a name inside it
trusts nothing else. (RFC 6761 asks resolvers to send `.localhost` to loopback; that is not relied on, and not
verified for the macOS resolver.) Additionally, while test anchors are loaded, slirp's
`host_domain` DNS responder (`resolve_dns_request`, `sheepssl_test_dns_addr`) remaps
`127.0.0.1` A-record answers for `*.localhost` names to `192.0.2.80` (`kTestLoopbackRemapHostOrder`,
RFC 5737 TEST-NET-1) before `sheepssl_dns_observe`: Open Transport refuses `127.0.0.1` locally
without touching slirp, whereas `192.0.2.80` traverses slirp to the bridge while
`Upstream::connect()` resolves `*.localhost` on the host. The scope is computed on the exact name the
connection uses: a `Host` that is not plain letters, digits, `-` and `.` (or a bracketed IP
literal), for example one with a NUL, CR, space, `%`, `@` or `_`, gets the `bad-host` error page
and no upstream connection. One line at start:
`[SHEEPSSL] test_anchors=loaded count=N scope=.localhost sha256=<first certificate>`, or
`test_anchors=refused reason=unreadable|empty|no-certificate|unterminated|bad-base64|too-many|not-a-certificate`,
after which the bridge runs with no anchors (it never fails open).

**CSS escape (`NS_SHEEPSSL_CSS_ESCAPE`, [#3756](https://github.com/khawkins98/NewSheep/issues/3756)).** Navigator 4.77 quits (its own bug: the same on
the JIT, the interpreter and QEMU) when a stylesheet holds a byte 0x80-0x9F followed by a
substantial amount of CSS; modern sites hit it through UTF-8 non-Latin text such as Japanese
font names. So the bridge rewrites every non-ASCII code point of a `text/css` response as a
6-digit CSS escape (`ヒ` becomes `\0030D2`, plus one space when whitespace follows, which the
escape consumes), which a CSS parser reads as the same code point (CSS Syntax 3, 4.3.7). It
applies only to HTTPS the bridge answers, to a 200 response with exactly one `Content-Type:
text/css`, no `Content-Encoding` other than identity, no `Content-Range`, a body of at most
2 MiB in UTF-8 or windows-1252 (decided as CSS Syntax 3.2 does: BOM, then the `charset`
parameter, then an exact `@charset`, then UTF-8). Invalid UTF-8 becomes `\00FFFD` when UTF-8
was declared; with no declaration such a sheet is relayed unchanged (its real encoding is the
referring page's, which the bridge cannot know). The escape step leaves ASCII sheets unchanged. With page simplification
enabled, the bridge also reduces CSS declarations on both ASCII and escaped sheets.
A `reduced=1` suffix records that change. Reduced sheets lose origin validators and
use the simplified page cache policy below. The rewritten response gets a new `Content-Length` (Content-Length, chunked and
close-delimited bodies are all re-framed); framing the bridge cannot follow switches that
connection to a raw relay. For a request whose path ends in `.css` the bridge drops
`Accept-Encoding`, because Navigator offers gzip and a compressed sheet cannot be rewritten.
Plain HTTP, the CA page and relayed modern TLS are never touched. One line per rewritten
response, sizes only: `conn=N css_escape=rewritten framing=length|chunked|close bytes_in=
bytes_out= escaped= replaced=`; a sheet left alone for a reason logs
`css_escape=skipped reason=compressed|too-large|charset|undeclared-not-utf8|range|transfer-coding|header-form|incomplete|output-too-large`.
One lifecycle line at start: `[SHEEPSSL] css_escape=on source=default`.
`NS_SHEEPSSL_CSS_ESCAPE=0|off|false|no` turns it off (`css_escape=off source=env`): stylesheets
then reach the browser exactly as the site sent them.

**HTML simplifier (`sheepssl_simplify` pref, `NS_SHEEPSSL_SIMPLIFY`, [#47](https://github.com/khawkins98/SheepStation/issues/47)).** On by
default since #47 slice 4 (`SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON 1` in `sheepssl.h`). Resolved
once per start like the bridge switch: a valid `NS_SHEEPSSL_SIMPLIFY` (`1|on|true|yes`,
`0|off|false|no`) wins, and `NS_SHEEPSSL_SIMPLIFY=auto` forces the product default; else the
per-Mac string pref `sheepssl_simplify` (`on|off|auto`, same spellings; no registered default, so
unset is `auto`; Mac Settings → Networking → **Simplify modern web pages** writes it, Automatic
being no key); else the product default. An unrecognised value in either input is ignored and
flagged. SheepStation scrubs `NS_SHEEPSSL_SIMPLIFY` from app launches. When on, the bridge rewrites a 200 `text/html` response (exactly one `Content-Type`, non-HEAD,
identity encoding, at most 4 MiB in and out, UTF-8 or windows-1252) with `simplify_html()`
(`sheepssl_html.h` lists the rules): scripts gone, HTML5 tags as HTML 4, one classic image per
`<picture>`/`srcset`, pure-ASCII text, and a one-line "Simplified by SheepStation · View original"
banner. Pure ASCII means U+00A0-U+00FF become named entities except the fifteen MacRoman has no
glyph for (`¤ ¦ ² ³ ¹ ¼ ½ ¾ Ð × Ý Þ ð ý þ`, which the browsers draw as `?`): those, in any spelling
(UTF-8, windows-1252 byte, numeric or named reference), become ASCII (`(currency) | ^2 ^3 ^1 1/4
1/2 3/4 D x Y Th d y th`; a fraction right after a digit gets a space, `3 1/2`) and count as
`fallbacks=`. The rewritten head says `Content-Type: text/html; charset=iso-8859-1` and
`Expires: Thu, 01 Jan 1970 00:00:00 GMT`, loses `ETag`, `Last-Modified`, `Content-MD5`, `Digest`
and `Content-Location`, so a cached simplified copy cannot revalidate as `304` once the
simplifier is off, and keeps every `Cache-Control` directive the site sent with an unqualified
`no-cache` added unless one is already there (a field-qualified `no-cache="Set-Cookie"` does not
count; plus `no-store` when only a `Pragma` line asked for it): a `no-store, private` bank page
stays `no-cache, no-store, private`. Whether adding only `no-cache` (not `no-store`) keeps Back
and POST result pages working in these browsers is UNMEASURED; IE over HTTPS historically treats
`no-cache` like `no-store`. The reverse case is not covered: a page cached while the simplifier
was off keeps its validators, so after switching it on the browser may revalidate it, get `304`,
and show the original until it refetches (the user handbook says so). While on, every request loses `Accept-Encoding` (not only `.css`), so pages
arrive uncompressed; a server that compresses anyway is relayed unchanged
(`html_simplify=skipped reason=compressed`). **View original** links to the same URL with
`sheepstation-original=1` appended as the last query component; the bridge removes exactly that
trailing component before the request goes upstream (the site never sees it) and relays that
response unsimplified, logging `conn=N html_simplify=original`. Only the page itself is
unsimplified: links followed from it are simplified again. The marker is site-controllable (a
site can link to its own pages with it), so the simplifier is never a safety filter. All bridged
connections share one 64 MiB budget (`kHoldBudgetMax`) for bodies held for rewriting, CSS and
HTML alike; a response that would pass it is relayed unchanged as it stands and logs
`<name>=skipped reason=budget`. One line per rewritten page, counts
only: `conn=N html_simplify=rewritten framing= bytes_in= bytes_out= scripts= renamed= images=
images_to_alt= entities= fallbacks= unknown= link=0|1`; a page left alone logs
`html_simplify=skipped reason=compressed|too-large|budget|output-too-large|charset|meta-charset|utf-16-bom|nesting|range|transfer-coding|header-form|incomplete|style:<why>`.
One lifecycle line at start, only while the bridge runs: `[SHEEPSSL] html_simplify=on|off
source=default|default(auto)|pref|env` (`default(auto)` only when `NS_SHEEPSSL_SIMPLIFY=auto` forced the default over the pref), with ` env=refused` / ` pref=refused` appended when that input held an
unrecognised value (ignored). The CSS escape and the simplifier are independent:
either may run alone. With both off the bridge relays HTTPS bytes exactly as before #3756; with
the simplifier off the bytes are exactly those of the CSS escape alone, and a
`sheepstation-original=1` marker is then forwarded to the site as written. Plain HTTP is not
simplified yet.

**WebP/AVIF conversion (#47 slice 5).** On the simplifier's switch (no switch of its own), and
only where ImageIO decodes both WebP (macOS 11+) and AVIF (macOS 13+): every supported Mac, since
the app needs macOS 15. The bridge then converts each `200` non-HEAD response with exactly one
`Content-Type: image/webp` or `image/avif` (identity encoding, at most 8 MiB, not marked View
original) to JPEG, or PNG when the frame has real transparency (colour channels matted onto white, because
Navigator 4.77 ignores PNG alpha and would draw transparent pixels black), at most 800 px wide and 2,000,000
pixels, EXIF orientation applied, frame 0 of an animated WebP. An animated AVIF (ImageIO type `public.avis`) is relayed unchanged
(`reason=type-mismatch`), and so is a frame that decodes with no visible pixel (`reason=decode`;
an AVIF whose `ispe` box understates the coded size does this). The head gets the new `Content-Type`
and loses `ETag`, `Last-Modified`, `Content-MD5`, `Digest`, `Content-Location` and
`Accept-Ranges`; `Cache-Control` is kept. Before any decode the body must be a complete RIFF/WebP
or ISOBMFF/AVIF container, ImageIO's sniffed type must match the declared one, and the header's
size must be at most 16384 px a side and 2^24 pixels; decodes share a 128 MiB memory gate
(waiting up to 10 s). HEIC and JPEG XL are not converted. The simplifier keeps a WebP/AVIF-only
`<img>` instead of its alt text whenever the converter is registered. One line per image:
`conn=N image_convert=rewritten framing= bytes_in= bytes_out= from=webp|avif to=jpeg|png in=WxH
out=WxH frames=N`, or `image_convert=skipped reason=not-webp|not-avif|truncated|bad-chunk|bad-box|no-image-box|type-mismatch|incomplete|no-frames|no-size|too-large-side|too-many-pixels|decode-busy|decode|encode|output-too-large|budget|compressed|too-large|...`
with the original relayed exactly as received.

**Reading it.** A positive render needs the `request=` line for the fresh URL (a test that must
match its own token runs with `NS_SHEEPSSL_LOG_URLS=1`, or times the request) **and** a
framebuffer capture of the page. A trust failure must show `upstream=failed ...
upstream_bytes_to_guest=0`. With SheepSSL off there must be no `conn=` line at all; port 443
then behaves exactly as before. Limits: TLS on ports other than 443 is not intercepted; DNS over
TCP is not observed (a name resolved that way yields a dotted-address certificate and a guest
name warning); guest-to-host aliases (`10.0.2.x`) are never intercepted except the CA port.

## Host-call Ethernet (`NS_2853_*`, [#2853](https://github.com/khawkins98/NewSheep/issues/2853))

The experimental host-call Ethernet driver is opt-in under **Mac Settings → Networking →
Ethernet adapter**, offered for Coherent 9.2.2 Macs with separate storage and automatic ROM
`v02.28`; every Mac uses GMAC unless that setting is changed. Same-process Restart, faulted
teardown and AFP are unqualified on this driver. Switches are listed in [DIAGNOSTIC-INDEX](DIAGNOSTIC-INDEX.md)
(`NS_2853_ETHER_NDRV`, `NS_2853_GUEST_IMPORTS`, `NS_2853_PCI_PEF`); runtime lines carry
`[ETHER-NDRV]`. The 2026-12-03 feasibility measurements (base `c96ea3218`: PCI interrupt
handler installed, DHCP, Finder, token-verified TCP/HTTP through slirp, AppleTalk Echo through
VDE, zero GMAC register accesses) are in the
[spike report](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/ETHERNET-NDRV-SPIKE.md).

**Reproduce the PCI arm.** The generator uses LLVM's PowerPC assembler, object reader and object
copier, and checks the original PEF digest and that no assembly relocations are unresolved:

```sh
trial_dir=$(mktemp -d)
python3 SheepShaver/tools/ether-ndrv/build.py "$trial_dir/ethernet.pef"
make -C SheepShaver e2e-net-fetch-922 SYSTEM=/path/to/installed-922.dsk \
  E2E_NET_FETCH_ARGS="--ether-pci-pef $trial_dir/ethernet.pef"
```

**Repeat the AppleTalk wire check.** Start a private VDE switch, run
`python3 SheepShaver/tools/ether-ndrv/aep_peer.py SOCKET ARTIFACT_DIRECTORY`, attach the PCI guest
to the same switch through its VDE backend, and open AppleTalk from **Control Panels**. The peer
records its random challenge before observing traffic and emits the Echo reply frame as hex on
success (measured once: all 16 challenge bytes returned, zero GMAC accesses).

**Reproduce the installer discovery run.** Build with `make -C SheepShaver build-ss`, then use a
fresh label and retention directory each time. The command below is arm B; arm A omits `NS_2853_ETHER_NDRV`; arm C adds
`--env NS_2853_REFUSE_NULL_CFM=1`; for the PCI driver add
`--env NS_2853_PCI_PEF=/absolute/path/to/ethernet.pef --env NS_2853_GUEST_IMPORTS=1`.

```sh
retention_dir=$(mktemp -d)
SheepShaver/tools/ns-boot-lock.sh shared --purpose "#2853 discovery" -- \
  SheepShaver/tools/sheep boot --profile newworld-native-product-v0228 \
  --optical "$(SheepShaver/tools/sheep resolve iso-922)" --timeout 100 \
  --label "i2853-$(uuidgen)" --env NS_ETHER_DLPI_TRACE=1 --env NS_UI_AUTH=1 \
  --env NS_TERM_DUMP=1 --env NS_2853_ETHER_NDRV=1 -- --retain-to "$retention_dir"
```

## Canonical IJIT cache route census (`NS_IJIT_ROUTE_CENSUS`)

`NS_IJIT_ROUTE_CENSUS=1` enables a default-off, count-only census for [#1164](https://github.com/khawkins98/NewSheep/issues/1164).
`[IJIT-ROUTE] armed=1` confirms the gate resolved. At process exit, the named
`route_census_report` dump prints eligible **post-shadow-publication** cache
lookup attempts, successful hits and their first retained instruction route:
RAM translation miss, BAT, PTE, real mode, sealed ROM, or other. The retained
record-kind totals include later words and boundary lookahead; their sum is
`records`, while the first-route totals sum to `hits`. An attempt that fails
revalidation remains a miss; it is never assigned the stale record's route.

`status=NO-POSTPUBLISH-LOOKUPS` means the relevant lookup path was never
entered, and `status=NO-CACHE-HITS` means attempts occurred but route prevalence
is still unmeasured. A missing exit dump is `UNPRINTED`, not a measured zero.
The census does not time revalidation, estimate a VM-on penalty, or prove any
Finder progress. Compare only arms with the same ROM, guest VM state, medium,
prefs, binary and diagnostic gates; a forced VM-zero stub is a separate state.

## Sampled canonical IJIT timing (`NS_IJIT_TIMING_SAMPLE_LOG2`)

`NS_IJIT_STATS=1` retains exact PRE/POST IJIT dispatch, hit, miss, bypass,
compile, and shadow-flush counts. It normally reads the thread CPU clock on
every dispatch. Add `NS_IJIT_TIMING_SAMPLE_LOG2=8` to time approximately one
in 256 eligible canonical IJIT dispatches instead; integer values 1–16 are
accepted, and unset or 0 keeps full timing. The fixed-seed selection is
repeatable and occurs after DR-arena dispatches have left for the interpreter.
The sampled total begins at that eligibility point; full timing keeps [#2121](https://github.com/khawkins98/NewSheep/issues/2121)'s
earlier start point, so their total brackets are not identical.

In sampled mode, `[IJIT-PHASE] timing_mode=sampled` prints exact phase counts,
`selected_dispatches`, accepted `sampled_*` outcome counts, and CPU sums. A
selection that crosses shadow publication is counted as `transition_dropped`
and contributes no CPU sum; `selected_unhandled` makes the remaining gap
explicit. Divide a sampled CPU sum only by its matching accepted denominator.
A phase with no handled timing sample prints
`NON-MEASUREMENT`; a POST phase without shadow publication or IJIT dispatch
still prints the stronger phase `NON-MEASUREMENT`. `[IJIT-STATS]` refuses its
whole-dispatch `cpu_ns_per_disp` summary in sampled mode. These sampled sums
are neither phase CPU totals nor a VM-on penalty. The clock and exact-count
work still perturb the run, so compare runtime only against an independent
guest milestone using the same binary, medium, prefs, and host-load rules.

## Canonical JIT entry-fault detail

`[GUEST-IJIT-FAULT]` accompanies the unchanged `[GUEST-IJIT]` status line only on
validated `ArchitecturalFaultAtEntry` in the canonical AArch64 dispatch lane. It is
ungated like that existing line and reports `pc`, typed `fault` plus numeric
`fault_id`, prepared `srr1`, interrupted `pre_msr`, planned `handler_msr`, and
`handler_pc`. It reads the existing outcome/CPU state before fault delivery; it does
not re-walk memory or change the exception. Unknown enum values retain their numeric
ID with name `Unknown`. This is a prepared-delivery receipt, not proof the handler
executed or returned. Malformed outcomes still take the existing fatal path before
this receipt. Other execution lanes and old logs do not acquire these fields.
Historical scope and the corrected MSR interpretation: [I1358 §5](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1358-5058FFC8-DODRIVERIO-THUNK.md#5-what-needs-a-boot-and-exactly-which-boot).

## Deferred JIT flush exposure census (`NS_JIT_FLUSH_GAP_CENSUS`, [#2967](https://github.com/khawkins98/NewSheep/issues/2967))

Default off; `NS_JIT_FLUSH_GAP_CENSUS=1` arms it. Every deferred JIT flush request goes
through `ns_jit_flush_latch_request` (the `[JIT-FLUSH-WAKE]` receipt counts them), but direct
block chains test no flag, so compiled blocks can keep running until the request is consumed.
The census prints `[JIT-FLUSH-GAP]` at READY and exit, per latch id: where each request was
made (`inner{c jit_direct jit_nested foreign walk_limit}`), the window to its consumption in
block-body entries and chain traversals (`win_entries{}`, `win_chains{}`, maxima, and `topN`
lines with the request and consumption PCs), what the consumption did
(`change{noop flush mirror}`), and `exposed`: flush consumptions whose window had at least one
block-body entry (`exposed_exact` when no block was inserted inside the window). For the XLATE
alias re-check it also prints the triggering writes (`mapping_writes{}`), the re-check outcomes
and whether BAT/SDR1 were back to their pre-request values at consumption. The `verdict=` line
reads `UNMEASURED` when the emitted body counter is zero (`witness=NON-MEASUREMENT`).

Method and limits. Block entries are counted by census-only emitted code (three 64-bit
increments per block, six host instructions each; on the installed 9.2.2 target that measured
+1.6% and +2.8% host instructions to READY against one census-off boot, [#2967](https://github.com/khawkins98/NewSheep/issues/2967)); DR emulator and arena blocks,
which have no entry poll, are counted too. Chains are derived: body entries plus poll returns,
minus ABI entries and jump-cache hits. Request origin comes from a frame-record walk compared
with `execute()`'s frame per depth. `exposed` means a block of the flushed cache ran while the
flush was pending; it does not show that the block computed a different result. Blind spot: the
census counts block entries, so code that runs in the rest of the requesting block after a
mid-block helper call returns into it (the DR stack-transition call, load/store and MMIO slow
paths) is not counted. Of today's latches only `xl_mmio` can be requested from such a helper,
and its consumption is a mirror clear, never scored as exposed; `nks` (the DEC seam) and
`vec_gate` are requested from C inside a block too but never fired in the measured boots, so
their placement is unmeasured. `ir_req_cons{}` and the `topN` lines' `req_ir=`/`cons_ir=` give
MSR[IR] at the two ends of each window (not of the blocks inside it). Off, no census
instruction is emitted and each C hook is one predicted byte test. Fixture:
`make test-jit-flush-gap`.


## Guest data-access observation lanes

**VERIFIED by source inspection at `31377307d` (2026-09-12), not a new boot or a
measured coverage fraction.** Scope: SheepShaver's macOS AArch64 host backend, including
HEAVY NewWorld execution. The reference arm at that inspection was ROM 9.0.1/v02.27 × guest
VM-on × `photoshop701-clean-benchmark-v2.dsk`; current configurations are the
[boot profiles](../../docs/dev/AGENT-CONTEXT.md#freshness-and-profiles). Do not equate that arm label with one data-access lane.

Three separate conditions matter: guest VM policy, current PPC MSR[DR]/shadow state,
and diagnostic route activation. `guest_dsi_live_route_enabled()` requires a nonzero
`NS_GUEST_DATA_MMU` request **and** an authorized ROM recipe (or sealed test lease).
Production interpreter admission also uses `NsPpcCanonicalDataAuthority`: published
shadow, an arena instruction with the emulator ready, or the gated early namespace
latch. That admission is not generally conditional on the diagnostic switch. Neither
condition alone says which host implementation executes a particular access.

| Execution route | What an interpreter-predicate probe sees | What it misses / must distinguish |
|---|---|---|
| PPC interpreter, including decode-cache execution and inline JIT fallback | Calls to `ppc_data_needs_canonical_dr1` from scalar, FP, multiple/string, reservation, cache-zero and vector handlers; admission is separate from observing an attempt. | Predicate calls are not completed memory transactions or retired instruction counts. Multiple/string operations split into word/byte calls; a failed conditional store need not attempt a write. |
| Ordinary AArch64 compilation | Only words actually sent through the interpreter bridge. `compile_one` explicitly refuses `lwz`/`stw` when the diagnostic live route is enabled. | This local refusal is not a blanket all-opcode or all-compiler guarantee. Other native memory forms and existing execution routes require their own hook. VM-off JIT totals cannot be compared as if this probe counted all accesses. |
| Canonical AArch64 compilation after shadow publication | Slow scalar outcomes and other data words selected for interpreter fallback. | Non-arena `lwz/stw/lbz/stb/lhz/lha/sth` use `emit_canonical_scalar_terminator`: a runtime realm helper selects native EMU/NATMEM access or interpreter slow path. Native outcomes bypass the interpreter predicate. Other fallback decisions depend on arena/subpage state and the session's data-real-mode state. |
| HEAVY arena / Apple's 68k engine | An interpreted PPC memory handler can reach the predicate even when its eventual backing is `NATMEM_EMU`. | `NATMEM_EMU` names a backing view, not proof that the interpreter predicate was bypassed. Native arena operations can bypass it. Neither PPC instruction PC nor an access count alone identifies a 68k client instruction. |
| Host helpers, devices, bridges and direct memory copies | Only an explicitly instrumented helper or memory operation. | These are not automatically covered by a guest PPC opcode-handler probe. Instruction fetch and QEMU observations are separate domains too. |

**Probe choice:** for a guest-data claim, identify the actual opcode/handler, native
compiler path, backing/realm and phase first. Pair counters and positive witnesses in
each relevant lane and time window. Record attempted access, admitted route and
completed/faulted outcome separately. A missing lane or missing receipt is UNMEASURED;
no percentage follows from source reachability or a large interpreter witness.
`NS_USE_JIT=0` removes native JIT execution, but does not turn a particular predicate
into a census of host/device writes or an instruction-retirement counter.

In particular, `NS_SHEEPMEM_DATA_CENSUS` counts calls that reach its note site within
`ppc_data_needs_canonical_dr1`, with a hit only when the **entire** EA/width lies in the
declared window. Native fast paths are absent; predicate fatal/earlier special returns
can also precede the note. A zero is limited to those witnessed calls, not all guest
memory activity. The older E2 “effectively complete” inference is withdrawn in its
[evidence owner](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1366-E1-E2-E3-EXPERIMENTS.md#what-e2-did-not-measure).

Source anchors (symbol names survive line movement):
[actual AArch64 backend](../src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp),
`canonical_scalar_shape`, `emit_canonical_scalar_terminator`,
`ppc_jit_aarch64_compile_canonical`, `compile_one`;
[interpreter](../src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp),
`execute_loadstore`, `ppc_data_needs_canonical_dr1`, `sheepmem_data_census_note`;
[data authority](../src/include/ppc_memory_realm.h), `NsPpcCanonicalDataAuthority`;
[diagnostic route](../src/kpx_cpu/guest_dsi_live.cpp), `guest_dsi_live_route_enabled`.
The separate `cpu/ppc/ppc-jit.cpp` is not the AArch64 backend cited here.

### Actual detached-tail scalar buffer observer

`NS_M18_ACTUAL_TAIL_SCALAR=1` is a separate default-off accessor observer. It does
not activate or relax the exact-v02.28 StartVM ledger used by
`NS_M18_FIRST_INTERP_SHADOW_SCALAR_LOAD`. It selects successful
`ppc_data_arena_shadow_read` calls intersecting the **current published** detached
tail `[shadow_ea+size, union_end)`, including boundary spans and either MSR[DR]
state. It retains the last 256 tail rows and the last two non-tail served control
rows per DR state in that same successful-publication generation. Sequence
numbers are per DR, across tail and control rows. Controls establish only their
own scalar boundary/time; compare their sequences to a target row before claiming
phase-local liveness. A control from another phase or DR state proves nothing
about the target window.

The endpoint records the original copied scalar buffer, assembled value,
reversal, PC/EA/width/MSR, every selected `owner:offset:host_pointer`, and the
active geometry/publication generation. Generation increments only at successful
shadow publication; it is **not** a PTE mutation generation or backing content
version. Generic scalar context supplies the actual decoder word and raw r24/r27;
other scalar callers print `context=UNAVAILABLE` and increment `missing_context`.
No instruction is reconstructed by rereading memory. All rows are `RAW_DATA`:
this does not authenticate a 68k opcode or legitimate JMP(A0) target producer.
The arena tail snapshot and architectural mapped EA are distinct namespaces;
geometry overlap alone cannot establish required backing.

`[ACTUAL-TAIL-SCALAR-ARM]` registers the named exit dump from the running lane.
`[ACTUAL-TAIL-SCALAR-SUMMARY]` prints DR-local served/tail counts, retained and
overwritten rows, refusal/context counts, generation changes and coverage.
Generation changes permanently refuse subsequent recording. Overwritten history
is `CENSORED-LAST-256`; context/refusal gaps are `REFUSED-INCOMPLETE`, not a complete
trace or a negative result. Zero served in a DR phase is NON-MEASUREMENT for that
phase. Missing arm/summary is UNPRINTED, never zero. Exit dumping uses the existing observer snapshot lock: a bounded64-attempt
reader copies saved rows under exclusion from opt-in writers; a busy writer
prints NON-MEASUREMENT with counts/rows UNPRINTED. The once flag is atomic. It
follows the existing named registry contract and has no new signal-safe claim; capture only after the owned runner's diagnostic termination and wait.

Native JIT, non-arena, inactive/HOST_ALIAS, stores and full-vector/bulk buffer reads are
excluded and UNMEASURED. Vector-element widths1/2/4, multiple/string, FP and other
scalar callers may reach the endpoint without generic context. The disabled
path retains cached checks/argument evaluation cost but performs no per-load
context-clear or ring writes; no measured cost claim follows. No mapping, operand, branch or guest byte is
changed. Observer cost and whole-emulator wiring remain UNMEASURED until a fresh
build/live grant. The extracted production-endpoint fixture is
`python3 SheepShaver/tools/tests/test_actual_tail_scalar.py`; it replaces pointer
resolution and existing diagnostic dependencies, so it does not certify Mach
allocation, dispatcher coverage, live fault capture or a repair.

### `NS_FP_TBSTORE_WATCH` — who stores timestamp doubles, on which lane ([#1959](https://github.com/khawkins98/NewSheep/issues/1959), [#1937](https://github.com/khawkins98/NewSheep/issues/1937))

`NS_FP_TBSTORE_WATCH=1` (or `=<path>` for a stream file; default off) logs 8-byte FP stores whose
value is a 25 MHz timebase count held as a double (sign clear, integer-valued, 0.5-1200 s of
ticks). [#1959](https://github.com/khawkins98/NewSheep/issues/1959) step 2 added it; a companion knob picks how the JIT's own stores are seen:

- `NS_FP_TBSTORE_MODE=decline` (the default): `compile_one` declines `stfd`/`stfdu`/`stfdx`/`stfdux`,
  so every double store runs through the interpreter hook. This slows the guest: [#1959](https://github.com/khawkins98/NewSheep/issues/1959)'s four
  step-2 boots under it never reached `[SYSV]`.
- `NS_FP_TBSTORE_MODE=native`: nothing is declined. Each native `lfd`/`stfd` form in a legacy or
  canonical block calls an armed-only full-save trampoline **after** the access, so the store
  under test is still the JIT's own. Unarmed codegen is unchanged.

In both modes the watch also attributes every 8-byte FP access to one of **six named lanes**,
so a zero on one lane cannot hide behind another's witness:

| Lane | Where the note comes from |
|---|---|
| `cached` | interpreter handler reached from a decode-cache block (the untagged default) |
| `interp` | `do_interpret`'s raw loop, which tags each instruction while armed |
| `jit_bridge` / `ijit_bridge` | a legacy / canonical block that handed the word to the inline interpreter bridge (every `stfd` in decline mode) |
| `jit` / `ijit` | a native `lfd`/`stfd` in a legacy / canonical block (native mode only) |

It keeps the last 64 TB-shaped stores (any target) and the last 64 TB-shaped `lfd` loads, with
the PC, LR, base register (`r1` is flagged `(stack)`), base value, EA and bits. Two triggers
capture the machine and let the run continue:

- **T1** fires on a prepared DSI at the two observed [#1937](https://github.com/khawkins98/NewSheep/issues/1937) CFM fault instructions,
  `0x500e4d08` or `0x500e02f8`, with DAR beyond logical memory and outside ROM. The first [#2040](https://github.com/khawkins98/NewSheep/issues/2040)
  VM-on capture saw 589 CFM-PC DSIs and 600 high-DAR DSIs on a *healthy* boot, so either broad
  condition alone spends its one image too early. This trigger misses other fault instructions.
- **T2** fires after `do_interpret` sees the 68k PC register r24 enter at `0..4` and progress
  monotonically through the vector table to r24=`0x10` (the CHK instruction at 68k PC `0x0e`).
  A healthy boot logged 776,696 high-to-low r24 edges under the first predicate. A direct jump
  to another low address, or a path that never reaches CHK, is outside this trigger.

At each trigger it prints registers, 0x200 bytes at `r1`/`a7`, and the rings. With
`NS_FP_TBSTORE_RAMDUMP=<prefix>`, the first trigger of each kind also writes one synchronous RAM
image.

Read the exit `[FP-TBSTORE] LANE <name> ... witness=` lines and `CAPTURE ... t2_witness=` before
trusting an empty ring or a T2 of 0. A lane that prints `NOT-LIVE` is UNMEASURED on that run.
`NS_JIT_INTERP_RANGE` composes with native mode to interpret a named writer, but it admits
**block start** PCs, so the range must cover the start of the writer's block. Either mode
perturbs timing, so an armed run is not a rate arm. Contract, blind spots and costs:
[`ns_fp_tbstore_watch.h`](../src/include/ns_fp_tbstore_watch.h). The offline lane proof is
`make test-jit-fptb-native`; the predicates' mutation check is
`make -C src/machine test_ns_fp_tbstore_watch`.

## W2.2 semantic record audit boundary

The generated [instrument records](DIAGNOSTIC-INDEX.md) have two distinct jobs:
source-name discovery and semantic guidance. The source scanner covers every in-scope
`NS_*` name it can establish from shipping source. Semantic columns are narrower: this
audit writes a value only when the source or the retained manual establishes that fact.
It does not infer a default from a variable's spelling, promote a nearby log line into
a receipt, or turn an absent marker into proof of silence.

The current audit in `tools/env_inventory.py` (`AUDITED_FIELDS`) covers 104 controls and 331 field values across `default`, `output_marker`, `lane_visibility`, `blind_to`, `issue`, `added`, `superseded_by`, and `receipt` (out of 1,028 owning records in `instruments.yaml`). The remaining semantic cells
are intentionally `null`: they are deferred because this source/manual pass cannot establish
them. A null is therefore not an assertion that a control is off, silent, lane-independent,
unblinded, issue-free, unadded, unsuperseded, or receipted.

The `purpose` column is separate from that audit and is not hashed into the reviewed snapshot.
It is the human documentation cell — what the control is FOR — carried forward verbatim from the
pre-migration catalogue, so that turning a document into records cannot quietly reduce a
documented variable to a bare name. `<repo-root>/tools/check_diagnostic_doc_parity.py` asserts it
against the archived baseline and, deliberately, against the **emitted** view rather than the
records: a record can exist while the consumer resolves nothing, which is exactly how the sibling
migration lost 18 of 50 labels with every gate green. A null `purpose` means the variable carried
no documentation before the migration either.

The generated-view checker enforces the reviewed snapshot. If a known value is changed or
nullified, validation fails; unknown cells remain permitted.
The checker also verifies that `DIAGNOSTIC-INDEX.md` is byte-identical to the records, so
the semantic view cannot silently drift from its source records. This is a partial audit,
not a completeness claim about semantic coverage of all 1,022 discovered in-scope `NS_*`
source controls (1,028 owning records and 188 printer anchors in `instruments.yaml`).

Note (post-rebase, W2.2): `NS_M18_ADDRESS_TSV`'s sole reader,
`SheepShaver/src/kpx_cpu/src/cpu/ppc/ns_m18_address_records.h`, ships in the sibling
address-records workstream (W2.1). That workstream merged to `main`, restoring the historical
Sep-2026 W2.2 snapshot's count of 724; as of 2026-11-29 `python3 tools/env_inventory.py check`
verifies **1,022** in-scope `NS_*` source controls, **1,028** owning records (`check-generated`),
and **188** printer anchors.

Deferred unknowns are principally controls whose semantics live only in source call paths,
controls named indirectly through shared helpers, and historical controls whose old prose
does not establish a current default or receipt. Resolve those by adding a source/manual
citation and a focused validator expectation; do not fill them from naming convention or
from a zero-valued run.

### What this document replaced — the pre-W2.2 originals are archived, not deleted

The two hand-maintained documents this migration retired are kept verbatim under
`docs/archive/2026-09/` (`docs/README.md` "Private development archive": archived docs are *kept rather than
deleted*). Everything the 10-column record schema has no room for — worked examples, per-knob
investigation history, the Machine Layer M2/M3a/M3b/M6a sections, the [#290](https://github.com/khawkins98/NewSheep/issues/290) `[HWINFO]`
publication walkthrough — is still greppable there:

- [`docs/archive/2026-09/DIAGNOSTICS-pre-w22.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09/DIAGNOSTICS-pre-w22.md)
  — the pre-migration manual (5,916 lines at `a772b0f49`).
- [`docs/archive/2026-09/DIAGNOSTIC-INDEX-pre-w22.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09/DIAGNOSTIC-INDEX-pre-w22.md)
  — the last hand-maintained catalogue. Its `Purpose` column is the pre-migration
  documentation baseline, carried forward into each record's `purpose` field and enforced by
  [`<repo-root>/tools/check_diagnostic_doc_parity.py`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/tools/check_diagnostic_doc_parity.py):
  no control documented there may lose its documentation in the generated view. **Do not edit
  the archived file** — editing it changes what that gate demands.

Archived text is evidence of what was true on 2026-09-04, not current guidance. Where a fact
there is still live it belongs in a record or in this manual — if you find one that is neither,
that is a defect worth fixing, not a reason to re-inline the old document.

### Bounded capture controls

The TraceDB controls are source-backed bounded views, not complete execution traces. `NS_M18_TRACEDB`
sees the legacy and uncached interpreter store seams and is blind to inline JIT stores;
`NS_M18_TRACEDB_JIT` sees inline arena stores only for its configured regions, optional writer-PC
filters, and covered opcodes. `NS_M18_TRACEDB_REGIONS` is a filter (the JIT path accepts at most
four regions and rejects additional input), so an address outside the set is **not in capture**,
not evidence that nobody wrote it. `NS_M18_TRACEBUF_LINES` and `NS_M18_TRACEBUF_MODE` control
retention (ring by default, or explicit `drain` mode); neither makes a trace complete after
overflow or outside the recorder boundary. `NS_M18_PC_SAMPLE` and `NS_M18_PC68K_SAMPLE` are
decimated samplers, not execution counters, and their silence leaves reachability unknown.

`NS_M18_SNAPSHOT_AT` captures guest RAM and CPU registers at one selected block-entry visit;
restore does not restore host/device state, so it is a checkpoint aid rather than a complete
machine snapshot. `NS_M18_MMU_LOG` is capped at eight records for the selected EA page and
does not establish runtime reachability when it emits nothing.

The NK delivery probes are similarly bounded. `NS_NK_DELIVER_DEBUG` reports only the first
eight post-NK-vector deliveries. `NS_NK_PROBE_DELIVER` and `NS_NK_PROBE_SKIP` are diagnostic
interventions: their environment-presence gates arm even for `=0`, DELIVER takes precedence,
and neither is observation of an authentic handler. `NS_NK_PROBE_HANDLER` has no independent
marker and is only an address input to DELIVER, so it is not live-handler proof. SKIP's
counter expression is unsequenced and does not certify powers-of-two scheduling.
`NS_NK_REGPROBE_PC` accepts at most four configured PC addresses; its AArch64 JIT block-entry
hook precedes the `NS_USE_JIT=0` gate, so it is not categorically interpreter-blind, but it
misses hook-bypassing execution and zero hits prove no non-reachability.

## Source-shape (structural) tests — what a green line does and does not certify

A family of suites under `SheepShaver/tools/` reads a `.cpp`/`.h` as **text** and
asserts that named seams are present, ordered, and not duplicated. They print
`[SOURCE-SHAPE] … STRUCTURAL guard …` on entry and
`[SOURCE-SHAPE] PASS (structural, not behavioural)` on success, and they share
`SheepShaver/tools/ns_source_shape.py`.

| | |
|---|---|
| **Certifies** | the seam is still present in the source, in the stated order, at the stated multiplicity — i.e. it catches an accidental deletion or duplication |
| **Does NOT certify** | that the seam executes; that it is reached on any arm (ROM × VM on/off × medium); that it emits anything; that what it emits is correct. **A seam wrapped in `if (false)` passes every one of these.** |

Members: `test_vm_activation_ledger_source.py`, `test_vm_activation_jit_boundaries.py`,
`test_c5_payload_landmark_census.py`, `test_c5_return_trajectory_latch.py`,
`test_c5_fetch_observer.py`, `test_c5_ptch_observer.py`,
`test_memsize_c5_ordering.py`, `test_nw_vm_range_adapter.py`,
`test_file_mapping_gestalt_observer.py`. Run the category with
`make -C SheepShaver test-source-shape`.

`test_nw_vm_range_adapter.py` additionally carries `VmRangeAdapterModelTest`, which
exercises a **Python re-implementation** of the range-validity rule. That is a model
test: it never touches the shipped C++, so the C++ can diverge from it silently.

**Two of them run inside `test-all-offline`** (`test-c5-structural-call-receipt`,
`test-nw-vm-range-adapter`). That is deliberate — they are cheap and need no build —
and the tier's completion banner now says so in its own output, so a green
`test-all-offline` cannot be quoted as behavioural evidence for those seams.
Behavioural evidence comes from `make test-jit`, the `src/machine` suite, and armed
boots; never from this family. ([#1307](https://github.com/khawkins98/NewSheep/issues/1307))

**Matching is whitespace-normalised** (`ns_source_shape.normalize`): whitespace runs
collapse, and whitespace that is not between two word characters is dropped. The
pre-[#1307](https://github.com/khawkins98/NewSheep/issues/1307) form matched raw substrings carrying embedded tabs and newlines, so a
semantically identical reformat produced a red that said nothing about the seam.
Measured on nine suites: the pre-[#1307](https://github.com/khawkins98/NewSheep/issues/1307) form was killed by a whitespace-only reformat
in 9/9 cases; the current form tolerates the reformat in 9/9 and still dies when the
seam is deleted in 9/9. Raw text is still available as `SourceText.raw` for the rare
case where a literal's internal spacing is load-bearing.

## Hard-won caveats (read before trusting any output)

These are the construct-validity traps that have repeatedly cost boots. The full blindspot
table is the [Warning matrix](#warning-matrix-anomaly-detection) below; these are the
load-bearing few:

- **QEMU TABLE `qualify=1` is an operation qualifier, not a semantic verdict.**
  The fixed default-off mode retains translation bytes and validity-qualified
  operands/windows; zero is data, unknown endian/width is not. No expected
  value/PA/opcode filters its event; `qual_end=1` only completes formatting and
  `max=1` does not terminate QEMU. See the
  [contract and normal host tests](#default-off-qemu-table-operation-qualifier).
- **`NS_PROBE_PC` is JIT-block-entry ONLY.** It fires when the PPC JIT *enters a block*. It is
  **blind to interpreted NK handlers** (the three-gate NK runs interpreted), blind to the arena
  (`0x6806xxxx`) and the relocated-NK decode-cache (`0x00f1xxxx`), and it **cannot read SPRs**
  like `SRR0`/`SDR1`. A silent `NS_PROBE_PC` there is the *wrong tool*, not a measured 0.
- **Under the `NS_TEST_JIT=1` opcode harness these three (`NS_PROBE_PC`, `NS_M18_REACH`,
  `NS_M18_TRACE_68K`) can only report VOID.** The harness compiles each block itself and calls
  the entry thunk directly, so `powerpc_cpu::execute()` — and the block-entry observer bank it
  hosts — is not on that path at all. Since [#1317](https://github.com/khawkins98/NewSheep/issues/1317) the run says so: an armed run prints a
  `[HARNESS]` line naming the reason, plus each instrument's own VOID verdict. Before [#1317](https://github.com/khawkins98/NewSheep/issues/1317) it
  printed *nothing*, not even the armed receipts, so an armed instrument and an absent one were
  the same empty log in the lane used for interpreter-vs-JIT differentials. Pinned by
  `make test-instrument-liveness` (cases 4 and 5).
- **`NS_M18_DECODE_TRACE` has separate observation units**, described under
  [DECODE-TRACE V2](#decode-trace-v2-observation-contract). Decode callbacks precede handlers;
  legacy JIT leaders, block containment, ISI attempts and vector fetch successes are distinct.
  `NS_M18_STEP_TRACE` still follows its existing per-instruction path; enabling DECODE_TRACE
  on a vector fetch does not activate STEP_TRACE or the other observers in that callback.
- **`NS_M18_PAGED_READ` length is DECIMAL and in 4-byte WORDS** (`:N` parsed by `atoi`, clamped
  to **1024 words = 4 KB**, raised from 64 on 2026-08-31 so a single dump can cover a whole 68k
  routine/loop body). To read those captured words back as 68k instructions, pipe the boot.log
  through **`tools/dis68k.py --log <run>/boot.log --start 0xADDR`** (see Probe/classify/analyze
  in `SheepShaver/tools/README.md`). It is the *only* reader that sees live three-gate NK/DR memory. Read the **RELOC copy
  `0x00f1xxxx`** for executed NK code — the static `0x50xxxxxx` ROM image is a *different build*
  (see memory `newsheep_executed_binary_not_rom`). `MEASURED(IDENTITY)` means the classifier said
  V==P, **NOT** that the guest NK's full DBAT/HTAB walk resolves that EA.
- **`timescale 1..16` / `NS_TIME_SCALE=1..16` is iteration tooling, not truth evidence.**
  The config preference persists the setting; the environment variable overrides it for a run.
  It coherently dilates TB/DEC, VIA/OHCI timers, scheduler and HLE Time Manager deadlines,
  `_Microseconds`, Mac `Ticks`/wall time, and Cuda RTC time. Scale `1` is the unchanged baseline.
  Never use a scaled run for an oracle comparison, truth-protocol claim, performance baseline,
  or boot-frontier checkpoint; the host input/IRQ loop and slot-VBL production remain real-time.
  `CONFIG-FP` records the resolved scale.
- **For a graduated default-on selector, raw absence is NOT an off arm.** Read the named
  `CONFIG-FP resolved=...` value and require explicit `=0` versus `=1` before comparing
  trajectories. The older `gates=` field is input provenance only. Authoritative policy:
  `docs/newworld-boot/GRADUATED-SELECTORS.md`.
- **A default-on fix keeps its `=0` opt-out as a rollback control.** When a fix is flipped to
  default-on, its explicit off value (usually `=0`) stays as a documented, permanent rollback
  control unless removing it is explicitly decided and recorded. It lets a field report be
  diagnosed by turning one fix off, and keeps pre-flip VM-on research runs reproducible on
  current binaries. Decided 2026-10-22 under [#1955](https://github.com/khawkins98/NewSheep/issues/1955). The catalogue entry in
  `docs/diagnostics/instruments.yaml` describes the opt-out as a retained rollback control,
  not a temporary one. Some older log lines still print `retained temporarily`; that text
  predates the decision.
- **Host-3D identity is policy plus liveness.** `CONFIG-FP host3d=requested/platform/resolved`
  names the selected authentic decoded-PM4 route; `inactive/none/cpu` means that route was not
  configured. Require terminal `[ATI-PRIM-SINK] host={...}` completion counters before claiming a
  workload exercised it. SheepStation bug reports extract both into `graphics-route.txt`. Restart
  and shutdown retire the owned PM4 queue before releasing renderer resources; a pending Metal
  submission at that generation boundary is fatal rather than being published into reset VRAM.
- **Guest region bounds** (so you point the right tool at the right world):
  | Region | Range | Notes |
  |---|---|---|
  | RAM | `0x10000000`–`0x20000000` | guest Mac RAM |
  | Arena (HEAVY 68k) | `0x68xxxxxx` | `NATMEM_EMU` low-mem page is private to the 68k emulator |
  | NK ROM (static image) | `0x5000xxxx` / `0x503xxxxx` | the ROM *file* build — NOT what executes under HEAVY |
  | NK reloc (executed) | `0x00f0xxxx` / `0x00f1xxxx` | the relocated copy the NK actually runs |
- **⚠ THE ROM HAS TWO 68k ENGINES; AN ADDRESS IS NOT ENGINE OWNERSHIP.** Both are
  ASCII-signed in the decoded image (MEASURED): an **interpreter** at `0x5036ea00`
  (`680x0 Emulation written by Gary Davidian`), dispatching through a flat direct-mapped
  table at `0x50380000` (`slot = 0x50380000 + opcode16 * 8`); and a **dynamic recompiler**
  at `0x503782a8` (`Dynamic Recompilation by Eric Traut, tuned by Bob Abeles, hacked by
  Murph`), code `0x50370000`–`0x50378xxx`, which emits translated 68k into a **RAM code
  cache**. Every `r24`-based instrument below (`NS_DR_R24_*`, `NS_PROBE_68K`,
  `NS_M18_REACH`, `NS_M18_TRACE_68K`) reads the **interpreter's** PC at the fixed-ROM
  dispatch seam. The recompiler emits its call/return endpoints inline into the cache
  (templates `0x5037717c` push / `0x50377514` pop), so **once a call site is linked control
  runs cache-to-cache and never re-enters ROM** — a fixed-ROM-address hook is structurally
  blind to that steady state. The lazy call-site linker in fixed ROM
  (`0x503778a0`–`0x503778dc`) sees **linking and misses, not every endpoint execution**.
  **Which engine is armed on a given boot is a MEASUREMENT** — the [#1088](https://github.com/khawkins98/NewSheep/issues/1088) `heavy-finder`
  calibration found the interpreter live and the recompiler *not* armed — so do not assume
  either state. **The seam that survives** when a ROM-address hook does not is the L3 trace
  DB (below): its capture is keyed on the **stored address** (region set), not on an
  executing ROM PC, so it records the guest's memory effects whichever 68k engine produced
  them — subject to its own lane limits (the interp seam sees interpreter-lane stores; the
  JIT-arena seam is additionally narrowed by `NS_M18_TRACEDB_JIT_PCS`). Read
  [`../../docs/planning/newsheep/2026-08-22-1086-two-68k-engines.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-22-1086-two-68k-engines.md)
  and its correction `2026-08-22-1088-cache-classifier-calibration.md` **before** designing
  any address-based 68k instrument; that doc marks its cross-engine-splitting hypothesis as
  NOT established, so cite only what it marks MEASURED.
- **The DR68K r24 ring is `prefetch+2`** — the logged 68k PC is two bytes ahead of the
  instruction being decoded. The dump's spatial/adjacency order is **not** temporal order; read
  the r24 timestamps, not the layout (memory `feedback_static_vs_temporal_order`).
- **⚠ `NS_PROBE_68K` / `NS_M18_REACH` match `r24 == target` EXACTLY — a LEADER-address probe
  systematically false-MISSes.** Same `prefetch+2` root: while a 68k instruction decodes,
  `r24 = leader + 2`, so a probe/REACH armed on a function's **leader** address never fires even
  though the code runs every time. **Probe at `leader + 2`** (e.g. arm `0x500112a2`, not the leader
  `0x500112a0`), or use `NS_DR_R24_STREAM` (whole-boot ground-truth trajectory, immune to the
  exact-match trap). **Every `0-hit`/`MISS` claim from a leader-address `NS_PROBE_68K`/`NS_M18_REACH`
  probe is SUSPECT** until re-checked at `+2` or against the r24 stream. This exact artifact produced
  the falsified "HEAVY never issues the `'pwpc'` connect / issuer `0x500112a0` 0-hit" line — R1
  (`docs/archive/2026-07/planning/newsheep/2026-07-12-101-r1-startboot-skip.md`) proved the issuer runs 11× when
  probed at `+2` (same-run leader-vs-+2 proof). Cf. memory `feedback_prefetch_plus2_anchor`.
- **⛔ `NS_M18_REACH` `in-arena hits=K` IS A SAMPLE COUNT, NOT AN EXECUTION COUNT (added
  2026-09-04, [#1166](https://github.com/khawkins98/NewSheep/issues/1166)).** The latch increments when `r24` is observed equal to the target **at an
  in-arena DR dispatch boundary**, so `K` inherits the same block-boundary/prefetch bias as `r24`:
  sampling density varies per ADDRESS with how the JIT splits blocks around it. Proven with no
  oracle by three **dominance violations in one run** — a `bne` reachable only by falling through
  an `addq` counted 60,639 against the `addq`'s 26,048, and two instructions four bytes apart
  differed by 2.3× (`docs/archive/2026-11/newworld-boot/I1166-REACH-COUNTS-ARE-NOT-EXECUTIONS.md`). A **HIT still
  proves reachability**; **never** compare `hits=` between addresses, read it as "loop iterations",
  or derive a rate from it. ⇒ **To COUNT, use `NS_DR_R24_STREAM`** (ordered tokens, counted
  offline). Same failure class as the rate sensor blind to 96% of its run and the
  `FRAME_WATCH_TOP=64` truncation: a confident number for a question the instrument cannot answer.
- **⚠ `NS_DR_R24_STREAM` records `postpublish=` in its header — READ IT (added 2026-09-04,
  [#1166](https://github.com/khawkins98/NewSheep/issues/1166)).** A stream armed at an early anchor fills its token budget immediately and can close
  before `[NW-VM-SHADOW] INSTALLED`; its header then says `postpublish=0`, and the run measured
  **early boot, not the post-publish dwell** — even though the run itself reached the publish.
  A clean result from such a stream does not speak to any in-dwell question. Worked example:
  `docs/archive/2026-11/newworld-boot/I1166-TICK-PROC-DISASSEMBLY.md` §7.3.
- **⛔ `[NW-VM-PAGE-COORD] REFUSED` VOIDS THE WHOLE VM-ON ARM — grep for it before reading any
  VM-on result (added 2026-09-11, [#1300](https://github.com/khawkins98/NewSheep/issues/1300)).** This marker is NOT env-gated: `ns_m18_patch_vm_page_coord()`
  (`SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp`, called unconditionally from `SheepExcProgramShim`)
  installs the copied-NK page-coordination seams — including the shadow-publish store — keyed by the
  **SEALED ROM-compat family**, and the measured recipe rows in
  `SheepShaver/src/include/nw_vm_page_coord_recipe.h` cover **v02.24 and v02.27 ONLY**. A healthy boot
  prints `[NW-VM-PAGE-COORD] installed admitted copied-NK seams family=v02.27 … at
  00f18a24/00f18a40/00f18a50/00f18ac8/00f18f60`. On any of the three `REFUSED` paths (no admitted
  sealed-ROM recipe / no measured window recipe for the detected family / copied-NK range
  unavailable — each names the detected family) **the seams are NOT installed, `[NW-VM-SHADOW]` never
  publishes, guest VM bring-up runs against an UNCOORDINATED NanoKernel, and any VM-on measurement on
  that ROM is a NON-MEASUREMENT.** On the v02.28 + photoshop-medium arm it ends in a guest
  `error type 226` bomb. **⚠ A guest bomb emits ZERO host-log error text**, so this line is often the
  ONLY host-side signal that the arm is void — on 2026-09-11 an investigator had it in the first ten
  lines of their first log grep, read past it as an informational skip, and lost a morning. Evidence:
  `docs/archive/2026-11/newworld-boot/I1300-V0228-PAGE-COORD-DIVERGENCE.md`, ledger row `1300-V0228-PAGE-COORD-REFUSED`.
  **⛔ This is NOT an invitation to widen the family gate.** The function's own "BOUNDED LIMITS — DO
  NOT WIDEN" header makes it fail-closed in both directions (an unrecognised family patches nothing; a
  recognised family must match EVERY expected word); a wrong site overwrites live supervisor code with
  an EmulOp and the damage surfaces far from its cause. Supporting a new ROM means **adding a measured
  row to that header**, never relaxing a comparison or reusing another family's offsets.
- **⚠ This index catalogues gates the SHIPPING tree reads. A miss here is NOT proof a gate was
  never built** (added 2026-09-07). Working, measured, default-off prototypes exist only on
  unmerged branches and are deliberately absent from the catalogue below, because listing them
  here would advertise a knob a fresh checkout cannot arm. They are indexed instead in
  `docs/archive/2026-11/newworld-boot/I1151-README.md` ("branch-only gates" table) and
  `docs/newworld-boot/SALVAGE-INDEX.md`. Worked example — `NS_VMEXP_PREVM_ARCH` and its
  `NS_VMEXP_ARENA_EFFECTIVE` arm, the pre-VM data-translation treatment: it has a real activation
  receipt (`[VM-ARCH-PREVM] activated pc=00f10604 sdr1=1fe0001f msr=00003000 action=flush-jit`) and
  a real A/B (HWM 27,934 vs control 27,587), yet **zero hits in `SheepShaver/src` here**. It lives
  on `research/681-sacrifice-launch` @ `176e60f59`; evidence, bounds and its stated retirement
  condition are in
  `docs/archive/2026-09/planning/newsheep/2026-08-20-681-pre-vm-data-translation-treatment.md`.

---

<a id="selection-guide--question--tool"></a>
## Selection guide — question → tool

Optimized for *"what do I use to answer X?"*. The curated matrix in DIAGNOSTICS.md has the
blindspot detail for the starred (★) rows.

> **⚠ BEFORE you re-boot to answer a store / writer / trajectory question — STOP and check the
> L2/L3 tools below.** The per-boot instruments in these tables (`NS_JIT_WATCH_ADDR`,
> `NS_M18_PAGED_READ`, `NS_PROBE_*`) answer ONE address per rebuild+boot (~45s). If you'll ask
> more than one such question, the "capture once, ask forever" L3 trace DB + the automated
> L2 racers answer them **offline / in one pass** — see the [Level 2/3 router](#level-23--capture-once--automate-before-you-re-boot)
> just below, or the [Standalone tool scripts](#standalone-tool-scripts-sheepshavertools) table.
> Re-booting per-address is the #1 slowness anti-pattern (called out 2026-07-07). Ladder + theory:
> [`docs/DEBUG-TOOLING-LEVELS.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/docs/DEBUG-TOOLING-LEVELS.md).

### Level 2/3 — capture-once / automate (before you re-boot)
| Your question | Reach for | Level |
|---|---|---|
| **Which gate SET is minimally sufficient to reach a rung / avoid a terminal?** | ★ `fleet-boot.py --ddmin` (Zeller minimization over the slot pool) | **L2** |
| **Does adding/removing gate X advance the boot? (closed-loop, automated intervention-over-inference)** | ★ `ss-converge.py` (propose → fleet-boot → ddmin → verdict) | **L2** |
| **Which whole config gets furthest, reproducibly?** | `fleet-boot.py` (race a matrix, rank furthest-first) | **L2** |

*(Full flags/examples: the [Standalone tool scripts](#standalone-tool-scripts-sheepshavertools) table + each tool's `README-*.md`.)*

### Execution / PC & control-flow tracing
| Your question | Reach for | Emits |
|---|---|---|
| **Where did a context switch / `rfi` go? (source PC → target)** | ★ `NS_DIAG_RFI_PROBE=1` | `[RFI-SEEN] #n pc=… srr0=…` (first 24 distinct rfi PCs + `[INT-STATE]`) |
| **Did a copied physical image match its source at `rfi`?** | `NS_DIAG_RFI_COMPARE=SRC,DST,LEN` (hex) | One `[RFI-COMPARE]` record when `SRR0` enters the destination range; four source/destination words through both physical and ordinary data-side views, plus current MSR/SRR1 |
| What 68k path led here? | ★ `NS_DR_R24_RING=1` | `[R24RING]` / `[R24RING-TAIL]` (68k PCs only; prefetch+2; **interpreter-side PC only** — that is, the 68k DR emulator's interpreter, blind to a live ROM recompiler's cache-to-cache steady state, see the two-engines caveat above). ⚠ Printed nothing under `NS_USE_JIT=0` (2026-10-03, n=1, [#2336](https://github.com/khawkins98/NewSheep/issues/2336)); use `NS_INTERP_PCHIST` there |
| What exact 68k path follows a late anchor? | `NS_DR_R24_STREAM=/path NS_DR_R24_START_PC=0xPC NS_DR_R24_STREAM_MAX=N` | `[R24STREAM]` plus an explicit armed/never-fired discriminator |
| What exact late ATADisk allocation/read/handoff state accompanied that path? | `NS_DR_R24_ALLOC_SNAPSHOT=1` with `NS_DR_R24_STREAM=/path` and a genuine `NS_DR_R24_START_PC` | `[R24-ALLOC-SNAPSHOT]` at exit; request/result, DDR load/D3 timeline, PB/CHS, registers, three memory views, checksum, call/entry |
| Which requested PC had a hook observation? | ★ `NS_M18_DECODE_TRACE='0xPC1;0xPC2'` | `[DECODE-TRACE V2]` with explicit observation units; no zero certificate |
| Did a late slot-1 alternate-context entry return through slot 0, and which authentic 68k instruction resumed first? | `NS_M18_XCUR_TRACE=1` + optional `NS_M18_XCUR_TRACE_AFTER=N` | `[XCUR-TRACE]` last-eight entry/return/`FIRST68K` ledger plus bounded identity census and conservation check. The PC is `prefetch r24 - 2` and loaded addresses are run-local. [#922](https://github.com/khawkins98/NewSheep/issues/922) joins every completed late exact-tip pair to one FE02 identity; [#752](https://github.com/khawkins98/NewSheep/issues/752) independently identifies its NativeATAMgr result/private-state loop. |
| Did exact v02.13 NativeATAMgr deliver completion to the request whose state-1 wait became terminal? | `NS_M18_V0213_ATA_REQUEST_TRACE=1` + `NS_JIT_NO_CHAIN=1` | `[V0213-ATA-REQUEST]` dynamic per-object wait/completion census, accept/reject/store conservation, overflow and rolling event ledger. Run-local heap addresses are evidence only for that run. |
| What wakes a NewWorld architectural nap? | `NS_M18_POWNAP_EE_LOG=1`; add `NS_DEC_PROBE=1` only when scheduler arm/fire ordering is required | `[POWNAP-EE]`, `[MSR-POW]`, `[DEC-ARM]`, `[DEC-FIRE]`, `[VCLK]`. [#754](https://github.com/khawkins98/NewSheep/issues/754): the balanced v02.13 branch wakes from authentic DEC; the 25 ms host cap may expose `b .` before a longer guest deadline, so cap exits are not missing-source evidence. |
| Which current SPRG3-selected DEC entry accepted a delivery? | `NS_NW_DEC_ROUTE_TRACE=1` | `[DEC-ROUTE]` on bounded resolved-entry changes, including delivery number, restart PC, SPRG3 table and entry. [#756](https://github.com/khawkins98/NewSheep/issues/756): exact v02.13 idle DEC uses `0x00f1785c`, restores the idle context, and returns to the scheduler rather than entering System `IntDecrementer`. |
| Which live scheduler queue contains the authentic `blue` task? | `NS_M18_BLUE_CTX=auto` | `[BLUE-CTX] AUTO-*`; bounded exact-one `TASK`/`blue` lookup, raw state/link cells, and linked queue tag. Auto mode is layout-neutral and never follows the later-family `TCB+0x88` ContextBlock contract. [#758](https://github.com/khawkins98/NewSheep/issues/758): strict v02.13 samples resolve `blue=0x1fefbe20`, unready on sole-member `DLYQ`. |
| Did `blue` transition unready/ready after authenticated [#1148](https://github.com/khawkins98/NewSheep/issues/1148) VM publication? | `NS_M18_VM_POSTPUBLISH_BLUE_LEDGER=1` + `NS_M18_VM_POSTPUBLISH_RECEIPT=1` | `[VM-BLUE-LEDGER]`; bounded chronological MakeUnready/MakeReady entries only after the receipt's postanchor. Each row retains the actual scheduler-side LR and raw wait operands; it does not infer a wait from an atexit task snapshot. |
| What are the native-lane postreceipt scheduler transition order and tick operands? | `NS_M18_VM_POSTPUBLISH_SCHEDULER_RECEIPT=1` + receipt | `[VM-SCHED-RECEIPT]`; at most 16 translated, read-only entries per direction at exact MakeUnready/MakeReady, retaining the true global ordinal, task identity, caller, deadline, and KDP tick/seen cells. A hot unready loop cannot hide the first ready row. |
| Which postreceipt visit to recurrent 68k continuation `5000ef00` can be paired across rigs? | `NS_M18_VM_POSTPUBLISH_CONTINUATION_TUPLE=1` + receipt; QEMU `pcs_after=0x00f18c28,watch_r24=0xffc0ef00,watch_tb=0xTB,watch_tuple=1` | `[VM-CONTINUATION-TUPLE]` / `[R24RING-QEMU-CONTINUATION-TUPLE]`; cap-16 `{boundary,A7,guarded return-long}` occurrence keys. The ordinal is local only; an empty/miss result is not a divergence without receipt/DR-live scope controls. |
| Per-instruction trace through an interpreted handler | `NS_M18_STEP_TRACE=LO-HI` (+ `NS_JIT_INTERP_RANGE`) | `[STEP-TRACE]` (interp-only) |
| Register/memory at a known JIT block-entry PC | ★ `NS_PROBE_PC=0xADDR[@rN=VALUE\|@lr=VALUE\|@always][:fields]` | `[PROBE …]` (JIT dispatch boundary; `lr` field supported; chained/mid-block entries remain blind) |
| Register an entry PC only after the code is loaded (avoids a stale heap PC) | `NS_RUNTIME_PC_PROBE=1` (experimental, default off) | RPC method43 status; see [`diagnostics/runtime-pc-probe.md`](diagnostics/runtime-pc-probe.md) |
| Which StartLib Driver Gestalt admission or startup-device eligibility gate rejects the queued DQE? | `NS_M18_STARTLIB_ELIGIBILITY=1` | `[STARTLIB-ADMISSION-*]` natural call ledger plus `[STARTLIB-ELIGIBILITY-*]` exact-signature, relocation-independent snapshots; read-only and fail-closed **&#9888; CODE NOT ON THIS BRANCH** — documented from PR [#387](https://github.com/khawkins98/NewSheep/issues/387) (`perf/jit-cr-bit-branches`); its findings are retained here but the implementing code was not harvested, so the gate will not fire. |
| Register/memory at a 68k instruction address | `NS_PROBE_68K=0xADDR[:N]` (⚠ matches `r24==addr` EXACTLY — arm at `leader+2`, not the function leader, or it false-MISSes; see prefetch note above) | `[PROBE68K]` |
| Force bounded JIT ranges to run interpreted (so a tracer can see them) | `NS_JIT_INTERP_RANGE=LO-HI[,LO-HI...]` (up to four; atomic rejection) | One admission line per range (enabler for STEP/DECODE trace) |
| 68k register file at execution time | `NS_M18_SNAP68K=1` | `[SNAP68K]` |
| Did Boot3 execute the pre-LoadVM C5 gate, and from which translated copy? | `NS_M18_C5_FETCH=1` | `[C5-FETCH]` |
| Did exact-v02.28 C5 execute and consume its real lowercase `ptch` resource? | `NS_M18_C5_PTCH=1` | `[C5-PTCH]` authenticated resource/payload lifecycle, bounded VMGlobals decision, RAM/page-range descriptors, initializer errors, exact return, and organic `Gestalt('vm  ')` result |
| First N JIT blocks at boot | `NS_LOG_FIRST_BLOCKS=N` | `[JIT]` block log |
| Hot-PC / region heartbeat sampling | `NS_JIT_DIAG_LOG=/path` (+ heartbeat) | `[HB …]`, `[RGN_*]` |
| Did the guest finish its idle service while a UI request was outstanding? | `NS_IDLE_STAT=1` plus an independent heartbeat | `[IDLE-STAT] checkpoint` every 30 s of completed idle calls. The last checkpoint bounds when idle completion stopped; its absence alone is not a liveness verdict and does not identify the blocking instruction. The exit summary can be lost on signal termination. |
| Which application processes does the guest Process Manager enumerate? | `NS_UI_PROCESS_CENSUS=1` plus exactly one guest-owned mode and explicit nonce-bound UIDUMP `processes:census-v1` request | `[PROCESS-CENSUS] BEGIN/CALL/RETURN/END` and `processCensus` JSON; after READY, idle EMUL_OP only, 64-entry bound and guest-returned end-of-list required. Default off; bare gate refuses without allocation/calls. W29 qualified one full census on ROM 9.0.1/NK v02.27 x VM on x private Photoshop 9.2.2 clone, timing unqualified; Quit acceptance remains UNMEASURED. [Contract](UI-INTROSPECTION.md#process-manager-census). |
| Does the host-nested census fail before or inside its first guest query? | `NS_UI_PROCESS_CENSUS_ENTRY_DIAG=1` plus the enabled explicit census request | `[PROCESS-CENSUS-ENTRY]` compares code/stack host aliases and authenticates an RTS-only control before GetCurrentProcess. At most 131 query windows plus RTS; W29 authenticated 21 full-census query returns once. Bare/conflicting modes refuse before the RTS control. [Contract](UI-INTROSPECTION.md#bounded-reentry-diagnostic). |
| Which live instruction produces the census AF0 error? | `NS_UI_PROCESS_CENSUS_FAULT_DIAG=1` plus both census and entry flags | `[PROCESS-CENSUS-FAULT]` pairs nested uncached scalar stores, records live A88F/AAFE paths and a candidate native entry. RTS-load and query-store positive controls; bounded and default off. [W24 record](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/sheepshaver-docs/PROCESS-CENSUS-W24.md): controls passed, error producer unmeasured across the canonical gap. |
| What native exception precedes the census SysError? | `NS_UI_PROCESS_CENSUS_NATIVE_DIAG=1` plus census, entry and fault flags | `[PROCESS-CENSUS-NATIVE]` retains canonical block entry/exit pairs and the first owned A9C9 format-E cause/native PC, with checked host reads. Bounded, default off, no route change. [W25 record](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/sheepshaver-docs/PROCESS-CENSUS-W25.md); [W29](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/sheepshaver-docs/PROCESS-CENSUS-W27.md#w29-retained-result-and-limits) qualified one full request without a sealed first-A9C9 fault. |
| Which portable 68k low-memory boot landmarks changed, in sampled order? | `NS_M18_BOOT_LADDER=1` | `[BOOT-LADDER]` baseline/change rows plus bounded liveness `SUMMARY`; NewWorld+paged, private EMU view only |
| Where is host wall/CPU time going across JIT, stubs, and 68k `r24` without disabling fastpath? | `NS_GUEST_SAMPLER_DIR=/abs/existing/dir` (fixture: `NS_TEST_JIT_GUEST_SAMPLER=1\|loop`) | `[CYCLE-SAMPLER] armed schema=4 ...` / `terminal schema=4 ... valid=1` + `cycle-sampler-<pid>.bin` (schema 4 `.bin`/`.threads.bin`/`.meta.tsv`/`.symbols.tsv`), preserving `[JIT-FASTPATH] state=LIVE` and `NS_JIT_CONTENT_REUSE=1` |
| Which AltiVec instructions are taking the JIT -> interpreter fallback bridge? | `NS_ALTIVEC_FALLBACK_CENSUS=1` | `[ALTIVEC-CENSUS] armed version=1 ...`, `[ALTIVEC-CENSUS] phase=...`, `[ALTIVEC-CENSUS] top rank=...` (zero hot-path alloc) |
| Which save-record depth (`> 2` vs `<= 2`) and unwind continuation path executed on `v02.28`? | `NS_SAVEREC_DEPTH=1` (add `NS_SAVEREC_RETURN=1` for unwind join) | `[SAVEREC-DEPTH]` histogram/WARN/exit (`read=phys-natmem`) + `[SAVEREC-RETURN] ARMED` / `phase=control|after-warning ...` |

**W29 arm-label correction:** its launch requested the narrow DR1 opt-in, but
frozen source `5638f14a1` has no consumer for that flag. The request was inert;
[route activation is unproven](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/sheepshaver-docs/PROCESS-CENSUS-W27.md#arm-label-correction-2026-10-01).
The census and query-return receipts retain their exact-binary scope.

### Memory read / seed / dump
| Your question | Reach for | Emits |
|---|---|---|
| Read live arena memory under the paged MMU | ★ `NS_M18_PAGED_READ=0xADDR[:len]` | `[PAGED-READ]` (len DECIMAL/words; reloc-copy rule) |
| Compare NATMEM and NATMEM_EMU views of one low-memory/InfoRecord address | `NS_M18_PAGED_READ=0xADDR[:len]` plus `NS_M18_PROBE68K_MEM=…` in the same boot stage | `[PAGED-READ]` + `[PROBE68K-MEM]`; measure whether backing is shared before naming a split; require observed sampling-phase agreement, since arming together does not establish the same stage |
| Write guest memory without a rebuild | `NS_SEED_MEM=0xADDR=0xVAL` (or `0xPC:0xADDR=0xVAL`) | `[SEED]` |
| Watch a guest address for changes | `NS_JIT_WATCH_ADDR=AAAA` (needs `NS_JIT_TRACE_RING=1`) | `[WATCH]` |
| Is an interrupted 68k context INTACT or LOST, and does anything resume it? | ★ `NS_M18_FRAME_WATCH=<lo>-<hi>:<framepc>[:<period_ms>[:<max>]]` (+ `_SELFTEST=1`, `_DUMP=<bytes>`, `_BAND=<lo>-<hi>`, `_TOP=<bytes>`, `_SPLIT=<lo>-<hi>`) | `[FRAMEW]` — latches 68k A7 at an r24 landmark, then samples A7, the stack below it, a checksum of that region, an EVEN-address scan for the exception frame's pushed PC, per-value counts in the latch window, and ordered rings of a code band and of FOREGROUND (shallow-A7) hits. `_SPLIT` counts one PC by depth — the DEEP arm is the in-run positive control for a FOREGROUND zero. ⚠ On this machine interrupt service shares the 68k stack, so a WHOLE-RUN count says nothing about the outermost frame: state the depth. Worked example: `docs/archive/2026-11/newworld-boot/I1151-FRAME-INTACT-VERDICT.md` |
| Did `ptch` 420's `StartVM` SHRINK its own resource handle (success) or DISPOSE it (failure), and when? | `NS_M18_PTCH420_SIZE_WATCH=1` (see also `NS_M18_PTCH420_DUMP=<path>`) | `[PTCH420-SIZE]` — host-side observer thread (writes NO guest memory) sampling the payload block's Memory Manager header every 50 ms plus one `atexit` line: physical/logical size, and the durable base receipt `[0x1804] - 0x6a6e` as an independent witness that the payload has not moved. A successful `StartVM` shrinks to `0x6b82` at payload `+0x6d9e`; a failing one `_DisposHandle`s at `+0x6da6`. ⚠ It arms from `CheckLoad`, not `check_load_invoc` — ptch 420 arrives via the 68k `vCheckLoad` EMUL_OP — and it prints a loud CANNOT-ARM line rather than degrading to a silent zero. Worked example: `docs/archive/2026-11/newworld-boot/I1151-PTCH420-HANDLE-SHRINK.md` |
| Dump guest low-memory | `NS_DUMP_LOWMEM=1` | `[LOWMEM]` |
| Dump the decompressed ROM for offline disasm | `NS_DUMP_ROM=/path` / `NS_DUMP_ROM_FULL=/path` | writes file |
| Memory snapshot after an elapsed-time threshold (not a PC trigger) | `NS_JIT_MEMDUMP_AT=<positive seconds>` + `NS_JIT_MEMDUMP_PATH=<private path>` | `[TIMED-RAM]` arm/check/due plus complete, failed or unmeasured receipt; first 16 MiB of `RAMBaseHost` at a legacy timer check; canonical lane explicitly unsupported (see timed-dump contract below) |
| Probe a 68k arena memory window | `NS_M18_PROBE68K_MEM=…` | `[PROBE68K-MEM]` |
| Is a memory region byte-reversed/bswap-corrupted? (read-only, no boot) | ★ `tools/ss-corruption-scan.py --in DUMP --base 0xADDR` | flagged table; exit non-zero on HIGH-confidence hit — see `tools/README-corruption-scan.md` |

### MMU / DBAT / paging
| Your question | Reach for | Emits |
|---|---|---|
| Enable the paged (software) MMU regime | `NS_M18_PAGED_MMU=1` | `[PAGED-MMU]` |
| Verify identity-mapping assumptions | `NS_PML_VERIFY_IDENTITY=1` | `[PML-VERIFY]`; on a normal `atexit` path also `[VM-CENSUS VERIFY]` (or its explicit `NOT ARMED` refusal) |
| Restore the legacy recursive HTAB reader/TLS guard for A/B | `NS_M18_PML_FLAT_PHYS_READER=0` | `[PAGED-MMU] live legacy phys-reader` |
| Disable the default identity-page classifier memo for rollback/A/B | `NS_M18_PML_IDENTITY_PAGE_CACHE=0` | `[PAGED-MMU] ... identity-page memo OFF` |
| Count identity-page memo hits/misses/fills (observer-only) | `NS_M18_PML_IDENTITY_PAGE_PROFILE=1` | `[PML-IDENTITY-PAGE-CACHE]` |
| Inject / trace DBAT mappings | `NS_M18_DBAT_INJECT=…` | `[DBAT-INJECT]` |
| JIT honors the MMU: re-alias DBAT EA windows onto PA backing (shadow-arena; zero codegen; [#142](https://github.com/khawkins98/NewSheep/issues/142)). **Default ON** on the paged-MMU path since [#146](https://github.com/khawkins98/NewSheep/issues/146) (2026-06-28): `ns_m18_bat_arena_notify_bat()` returns early only for `=0` or an active native aperture, and its caller runs only under `PagedMmuEnabled()` or a live guest DSI/ISI route, so paravirtual never reaches it | `NS_M18_BAT_ARENA=0` opts out | `[BAT-ARENA]` |
| /mmu=S1 shadow-verify: cross-check OF `/mmu` against the `pml` (non-behavioral, default-OFF; [#138](https://github.com/khawkins98/NewSheep/issues/138)) | `NS_M18_MMU_S1=1` | `[S2B-MMU-S1]` AGREE/DIVERGE/SHADOW |
| Trace NK MMU activity (every interpreted `mtsdr1` as `MTSDR1 pc= val=`, plus BAT writes) | `NS_M18_NK_TRACE=<file path>` — the value is the output path; `=1` writes a file named `1` | NK MMU trace file (line-buffered, survives `abort()`) |
| Which KDP do kernel-data consumers read, and was an SDR1 write foreign? | always on; `NS_NK_KDP_FROM_SDR1=1` restores the pre-identity per-read derivation for A/B | `[NK-KDP] SDR1 class=established\|foreign\|kernel-return\|relocated\|provisional-follow\|ambiguous-follow` (bounded), `[NK-KDP] HLE-REFUSED`, `[NK-KDP] SNAPSHOT`; see [NanoKernel KDP identity](#nanokernel-kdp-identity-nk-kdp) |
| Benchmark vm-access under S1 | `NS_S1_BENCH_VMACCESS=1` | bench line |
| Select NewWorld memory architecture (`coherent` default, `newclassic` [#2851](https://github.com/khawkins98/NewSheep/issues/2851); `routed` retired) | `NS_ARCHITECTURE=coherent\|newclassic` (`coherent` default) | `[ARCHITECTURE] SELECTING ...`, final `[ARCHITECTURE] architecture=...` (refuses retired `routed`) |
| Coherent Memory live translation (`guest_tlb` + HLE accessor) | `NS_M18_XLATE=1` (set by `coherent`) | `[XLATE] REQUESTED / ARMED / LOW-ALIAS ACTIVE / VM-SHADOW DECLINED / REPORT` |
| Control NewWorld StartVM policy ([#3451](https://github.com/khawkins98/NewSheep/issues/3451) scoped default) | `NS_M18_GUEST_VM_OFF=0\|1` (unset = `guest-controlled` in exact v02.28/Coherent/128-512 MiB scope, `hybrid` elsewhere) | `[VM-STATE] policy=guest-controlled\|hybrid source=...`, `[VM-STATE] state=...`, `[VM-STATE] decision=declined` |

### Exceptions / interrupts / NK delivery
| Your question | Reach for | Emits |
|---|---|---|
| Did the AArch64 JIT meet — or bypass — a pinned vector-custody site? ([#1249](https://github.com/khawkins98/NewSheep/issues/1249); since [#2210](https://github.com/khawkins98/NewSheep/issues/2210) the custody guard is gone and the interpreter runs the word permissively, but the pin, bailout and both lines are kept under [#2211](https://github.com/khawkins98/NewSheep/issues/2211)) | always on, no env var; compile-time only, latched to one line per site | `[VECTOR-PIN] jit-bailout` = site refused by the emitter and routed to the guarded interpreter handler; `[VECTOR-PIN] *** BYPASS` = site compiled natively, so `ns_m18_vector_unavailable_guard` never sees it. A bailout line means the JIT **compiled a block containing** the site; it is not an execution count, and its absence is not proof the site never executed. |
| Override resolved exception entries for no-rebuild iteration | `NS_EXC_ENTRY=0xINT[,0xSC[,0xEXT]]` | one `[EXC] entry table override (NS_EXC_ENTRY)` configuration line; this does not log exception entries, and the no-comma form preserves the syscall default |
| Restore the legacy `sc` no-op when the non-NK syscall entry is unresolved | `NS_EXC_SC=legacy` | no per-syscall log; if the syscall entry is resolved, one `[EXC] WARNING: NS_EXC_SC=legacy is INERT` line |
| Bare-exception path detail | `NS_EXC_BARE=1` | `[EXC]` |
| Which address does the host fault handler trust for every fault in this run? ([#2042](https://github.com/khawkins98/NewSheep/issues/2042)) | always on, no env var needed; `SIGSEGV_MACH_FAULT=slow` is accepted, `=fast` is refused on this build | one `[MACH-FAULT-LATCH] path=slow first_far=… code1=… codes=<bits> env=… reason=…` line at the first host fault, plus a `REFUSED env=fast` line when `=fast` was asked for. With 32-bit Mach exception codes (no `HAVE_MACH64_VM`, today's macOS build) the path is always `slow`, the full FAR from `thread_get_state`; `code1` is the truncated, sign-extended code value. The tag avoids the word `SIGSEGV` on purpose, because several log parsers read that word as a crash. It names the first fault only, not later ones, and says nothing about code that reads `SIP->addr` without calling `sigsegv_get_fault_address()` |
| NK interrupt-delivery debug | `NS_NK_DELIVER_DEBUG=1` | `[A1-DELIVER #n]`; first eight post-NK-vector deliveries only, not a complete delivery trace |
| Exactly what frame did the guest's exception handler receive (vector, SRR0/SRR1, MSR before/after, DAR/DSISR, handler, walk class and word at aligned SRR0, which is the adjacent word for G4 LE), when, and with which `sc` arguments? | `NS_EXC_RING=N` (1..4096; first N + last N kept), optional `NS_EXC_RING_PC=lo-hi`, `NS_EXC_RING_VEC=0x400,0x300`; freeze at the moment of interest with `NS_EXC_RING_FREEZE_AFTER_PC=<hex>[,N]` (N more admitted rows after the first delivery with that SRR0, default 64) and/or `NS_EXC_RING_FREEZE_AFTER_NS=<ns since start>`; add `NS_ICOUNT_EXACT=1` for `icount=`; add `NS_TERM_DUMP=1` when the run ends by SIGTERM | `[EXC-RING] ARMED ... freeze= t0_mono_ns= t0_realtime= icount=`, then at exit `[EXC-RING] summary seen= admitted= ... by_vec:`, a `[EXC-RING] freeze trigger= state=armed\|fired\|frozen ...` line when a trigger is set, and one row per kept delivery, e.g. `[EXC-RING] #1 part=first vec=0400 site=HOST_ISI/guest_isi_apply_plan srr0=10012120 srr1=10000020 msr_before=00000020 msr_after=00000000 handler=00f13940 tgt=ram dar=- dsisr=- walk=guarded pa=- pte1=0020010a word=noroute t_ns=4145083 icount=-`; a `vec=0c00` row adds `r0= r3= r4= r5= r6= sprg3= slot30= kdp= kdp390= slot_differs= r5s='AltR'` (r5 as an OSType when printable, else `-`; `slot30` is `[SPRG3+0x30]`, the slot the real 0xC00 stub enters, `kdp390` is `[KDP+0x390]`, the NK-supervisor route's target, `unread` when the safe read refused). `t_ns` is host `CLOCK_UPTIME_RAW` since process start (align to wall clock with `t0_realtime`); `icount` is block-granular, so it lags within the delivering block and orders rows rather than counting exactly. Observation only. Covers every `apply_exception_entry` call (interpreter and JIT) plus the legacy direct EXT branch (`site=DIRECT/ext_static`); blind to traps that never reach an architectural entry and to NK software dispatch after the vector. `sc` reaches the applier on both engines (the JIT hands sc to the interpreter); host-served `sc` (newclassic, `NS_EXC_SC=legacy` illegal path) and EmulOp KCalls are not rows. No on-demand dump exists; use a freeze trigger. `walk=`/`word=` are the architectural walk of SRR0 at delivery, not the translation the emulator used ([catalogue](DIAGNOSTIC-INDEX.md)) |
| Which handler does `sc` enter, and can I go back to the old route? | default: NK-supervisor `sc` enters current `[SPRG3+0x30]` (read physically) with r1 = handler and LR = `0x00000c24`, as the real 0xC00 stub leaves them, after SPRG1/SPRG2 take the original r1/LR; LR is checked against the ROM's 0xC00 template at the first call; `NS_EXC_SC_VIA_SPRG3=0` restores `[KDP+0x390]` with the caller's r1/LR | at the first NK-supervisor `sc`: `[EXC-SC-SPRG3] route=sprg3+0x30 r1=handler lr=00000c24 lr_source=rom-template\|derived-harness\|DERIVED-UNVERIFIED\|REFUSED-MISMATCH ...` (a stock boot passes only with `rom-template`) or `[EXC-SC-SPRG3] ESCAPED`; `ROUTED-DIFFERS #n ... handler= kdp_handler=` for the first 16 calls whose target differs from `[KDP+0x390]` (agreeing calls are only counted); `FALLBACK #n reason=unsupported-msr\|no-table\|no-handler\|stub-mismatch ... sprg3= slot=` for the first 16 of each reason (that call then uses `[KDP+0x390]` and the caller's r1/LR; every fallback is counted); `summary routed= routed_differs= fallback_*= lr_source=` at exit. A bad value prints `REFUSED` and keeps the default. Differences from the old route, each closer to hardware and measured by `routed_differs=`/`fallback_*=` on the stock 19cebf4b boot (zero differences and fallbacks): `NS_M18_NK_KDP_LIVE=0` no longer steers `sc`; the slot is read as the raw physical word, without `ReadMacInt32`'s EDP/inforec-alias/IRP redirects; an unresolved `[KDP+0x390]` with a resolved slot now enters the slot's handler instead of aborting. Pair with `NS_EXC_RING` to see `handler=` and `slot_differs=` per call. Harness-verified; see the [guest measurement](PPC-LE-MODE.md#guest-measurement) ([catalogue](DIAGNOSTIC-INDEX.md)) |
| Run guest code with `MSR[LE]=1` (Virtual PC 6.1's x86 engine) as a G4 does, or stop at it? | `NS_PPC_LE_MODEL=stop` (default outside G4) or `munge` (G4 default) (interpreter only; see [PPC-LE-MODE.md](PPC-LE-MODE.md)) | `[PPC-LE] ARMED model=` when set; `[PPC-LE] STOP reason=le-fetch-under-stop-model` at the first LE fetch under `stop`; under `munge`: `EDGE #n be->le\|le->be ... site=` (first 16 MSR[LE] changes), `FETCH #n` (first 4), `ALIGN #n ... dar= dsisr= vector=` (alignment interrupts, first 16), `DSI #n ... dar= munged=`, `MMIO #n`, and at exit `SUMMARY ... diverts=`. A data access with LE set that did not come through the LE model stops (`le-data-access-outside-le-executor` / `-without-le-fetch`). No line at all means no LE event happened, not that LE was handled. See the [guest measurement](PPC-LE-MODE.md#guest-measurement) ([catalogue](DIAGNOSTIC-INDEX.md)) |
| When another supervisor owns the CPU (Virtual PC 6.1: its own SDR1, SPRG0, SPRG3), where do its exceptions go, and can I go back? | default: when SPRG0 differs from the established NanoKernel identity outside a kernel relocation (foreign realm), ISI/DSI/EXT/LE alignment/program/FP-unavailable/DEC/sc/AltiVec-unavailable enter the PHYSICAL vector with the architectural frame only, after the vector page is checked against the measured stub shape; `NS_EXC_GUEST_VECTORS=0` restores the NanoKernel routes | `[EXC-GUEST-VEC] ARMED gate=` at the first realm check of any run; `vec=0400 realm=foreign pc= srr0= msr= sprg0= sprg3= stub=ok shape=full\|dispatch entry= slot= handler= #n` (first 16 per vector); `stub=refused reason=unsupported-msr\|no-shape\|stub-unreadable\|stub-mismatch\|no-table\|slot-invalid at= got= want= lane= ... STOP` (a fail-stop, never a NanoKernel fallback); `summary gate= routed= <vec>=n refused= foreign_escaped=` at exit and on those stops. A stock boot must read `routed=0`. Harness-verified (`make test-jit-guest-vectors`); see the [guest measurement](PPC-LE-MODE.md#guest-measurement) ([catalogue](DIAGNOSTIC-INDEX.md)) |
| Probe NK deliver / handler / skip | `NS_NK_PROBE_DELIVER` / `NS_NK_PROBE_HANDLER` / `NS_NK_PROBE_SKIP` | `[NK-PROBE] DIAGNOSTIC deliver` or `SKIP twi`; DELIVER/SKIP use environment presence (including `=0`), DELIVER takes precedence, HANDLER has no independent marker and is not live-handler proof, and these are interventions |
| Did PROGRAM#4 IRQ get consumed? | `NS_NW_IRQ_CONSUME=1` | `[IRQ-CONSUME]` |
| Trace host IRQ assertion calls and fresh-edge outcomes | `NS_NW_HOSTIRQ_EDGE_TRACE=1` | power-of-two sampled `[EDGE-TRACE]` summaries; this observes the producer, not consumption or guest delivery |
| Register probe at NK PC | `NS_NK_REGPROBE_PC=0xADDR[,0xADDR...]` | `[NK-REGPROBE]` / `[NK-REGPROBE-DR68K]`; at most four configured PC addresses (not a four-hit cap), block-entry hook precedes `NS_USE_JIT=0` and is not categorically interpreter-blind, misses hook-bypassing execution, and zero hits prove no non-reachability |
| Synthesize a decrementer interrupt | `NS_SYNTH_DEC=1` | `[VCLK]` / synth |
| Decrementer expiry probe | `NS_DEC_PROBE=1` | `[VCLK]` / dec log |
| Record the first N exact guest DEC writes | `NS_DEC_WRITE_TRACE=N` | `[DEC-WRITE]` |
| Bound DEC expiry to a 60 Hz floor (diagnostic intervention) | `NS_M18_DEC_60HZ=1` | no observation marker; this changes expiry timing and must be labelled an intervention |
| Restore suppression of asynchronous DEC delivery | `NS_M18_DEC_DELIVER_OFF=1` | `[NK-SUP]` resolved DEC delivery status |
| Trace MMIO accesses with architectural PC snapshots | `NS_M18_MMIO_PC_TRACE=1` (or `LO:HI`) | `[MMIO-PC]`; nested native calls may report the outer dispatcher, not an exact fault instruction |
| Trace IRQ-chain stages | `NS_M18_IRQ_TRACE=1` | `[IRQ-TRACE]`; stage logging is not proof of end-to-end guest consumption |
| Log illegal instructions | `NS_LOG_ILLEGAL=1` | `[NS_LOG_ILLEGAL]` |
| Trap-byte / trap-register dump | `NS_DUMP_TRAP_BYTES=1` | `[TRAP-BYTES]` / `[TRAP-REGS]` |
| Redirect forge EDP or IRP page under Coherent Memory / XLATE (WP3 Stages 6 & 8) | `NS_WP3=...,edp-one-page` (auto-armed under Coherent VM-on 128-512 MiB) / `NS_WP3=...,irp-one-page` | `[WP3-EDP] ARMED / JIT-DATA-FILL` and `[WP3-IRP] JIT-DATA-FILL / INTERP-DATA / HOST-DATA / RESET / SUMMARY` (see [WP3 section](#wp3-cpu-contract-experiment-default-off)) |
| Sample exception rates, ATA sectors written, and guest clock once per second | `NS_EXC_RATE_SAMPLE=1` | `[EXC-RATE] ARMED` and `t_ns=... dec=... sc=... program=... ext=... sec_wr=... nap_s=... guest_s=...` (no observer bit) |
| Partition prepared DSIs by fault-PC bucket and DAR refault distribution ([#1621](https://github.com/khawkins98/NewSheep/issues/1621) Q7 / [#1970](https://github.com/khawkins98/NewSheep/issues/1970)) | `NS_NK_MEMRETRY_CENSUS=1` | `[NK-MEMRETRY-Q7] ARMED`, `DSI`, `HANDLER`, `FAULT-PC`, `LANE`, `INTERP-VEC-LEAF`, `PAGES`, `VERDICT` |
| WP4 physical EXT/arena-poll/program trials & raw DEC witness ([#3117](https://github.com/khawkins98/NewSheep/issues/3117), [#3256](https://github.com/khawkins98/NewSheep/issues/3256)) | `NS_WP4_EXT_TRIAL`, `NS_WP4_EXT_FOLLOW`, `NS_WP4_ARENA_POLL`, `NS_WP4_EXT_CONTEXT`, `NS_WP4_EXT_PATH_CENSUS`, `NS_WP4_PROGRAM_EXC`, `NS_WP4_PROGRAM_WITNESS`, `NS_WP4_DEC_FRAME` | `[WP4-EXT]`, `[WP4-ARENA-POLL]`, `[WP4-CONTEXT]`, `[WP4-PATH]`, `[WP4-PROGRAM]`, `[WP4-PROGRAM-WITNESS]`, `[WP4-DEC-FRAME]` (see [WP4 observers](#wp4-observers-default-off-3117-and-3256)) |

### Boot-stage / heartbeat / liveness
| Your question | Reach for | Emits |
|---|---|---|
| Dump everything at termination (atexit) | `NS_TERM_DUMP=1` | terminal dumps (pairs with most probes) |
| What is spinning at a stall? | `NS_JIT_RING_DUMP_ON_STALL=1` (needs ring) + `NS_BOOT_STALL_SECS=N` | `[STALL]` + ring dump *(gap: no single "what's spinning" oracle — combine ring + DECODE_TRACE)* |
| Ring dump at a PC / after delay | `NS_JIT_RING_DUMP_AT_PC` / `NS_JIT_RING_DUMP_AT_PC_DELAY` | ring dump |
| Count EmulOp invocations | `NS_EMULOP_COUNTS=1` / `NS_EMULOP_TRACE=1` | `[EMULOP-…]` counts |
| Boot-stall watchdog | `NS_BOOT_STALL_SECS=N` | `[STALL]` / `[ALARM]` |

### Machine-layer / MMIO / devices
| Your question | Reach for | Emits |
|---|---|---|
| Select machine profile | `NS_MACHINE=…` / `NS_NW_MODEL=…` | `[MACHINE]` |
| Enable / strict-check the MMIO bus | `NS_MMIO_BUS=1` / `NS_MMIO_STRICT=1` | `[MMIO]` |
| Trace Cuda packets / VIA | `NS_CUDA_TRACE=1` / `NS_NW_VIA_IFR=…` | conditional `[CUDA-TRACE NN]` packet records / `[VIA]` |
| Where does captured (grabbed) host mouse motion go before it reaches the guest, and how long did SDL events wait to be dequeued? | `NS_INPUT_MOTION_TRACE=1` | `[MOTION]` — `scale` (window→guest-pixel conversion), reversal-safe `maxerr` (must stay below one pixel), `legacy_maxerr` (same-run pre-fix control), per-axis converted-delta `moved`/`subpx` validity guards, `queue_us=(avg,max)` (SDL generation→SheepShaver dequeue only), and `invalid` (must be zero). `mousegrabscale` sets linear relative sensitivity (default 150%); prints a **measured zero** with an ungrabbed-event count when no captured motion arrived. ⚠ **The `[MOTION]` figures above are grabbed-path only, but the gate is NOT** — the same switch also prints `[MOTION] absolute path: … -> guest cursor …` for the ungrabbed/VNC path, and `[ADB-MM] branch=` from `shared/adb.cpp:992`, which names which of the five ADB mouse-sink branches consumed the motion. ⛔ **`[ADB-MM]` is blind to the USB transport:** under `mousebus=usb`, and under `mousebus=auto` when USB hardware is present, host motion goes to `usb_host_mouse_motion()` and never reaches `ADBMouseMoved()`, so a zero `[ADB-MM]` count on an **armed** run is a measured fact about the ADB sink and says nothing about whether input was delivered. Read `[input] mouse transport:` before reading `[ADB-MM]`. Absolute USB publishes the already-read valid RawMouse through `ADBObserveGuestCursor` after a host target exists, including unchanged positions; relative USB retains its motion/periodic publishers. Relative/no-target/unavailable absolute refreshes publish nothing. The feed records guest coordinates, not target delivery or visible rendering; added absolute-path mutex cost is UNMEASURED. Boot it grabbed with `--prefs SheepShaver/tools/prefs-templates/heavy-grabbed-motion.prefs` |
| Trace or disable the NewWorld HLE→native Cuda ADB seam | `NS_M18_ADB_HLE_TRACE=1` / `NS_M18_ADB_HLE_BRIDGE=0` | `[ADB-HLE-TRACE]` request registration plus `[CUDA]` (`apoll`, `apoll_pkts`, `sr_rx`); the disable is the pre-PR-[#351](https://github.com/khawkins98/NewSheep/issues/351) recovery A/B |
| Did the USB mouse signal resume after guest sleep? | always-on exit counter | `[USB-GATE] OHCI accesses: ... remote-wakes=N` counts device resume signals, not guest recovery. Require a captured interaction after mouse-only wake. Contract and limits: [USB-MOUSE-WAKE](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/USB-MOUSE-WAKE.md). |
| PIC config / force | `NS_NW_PIC=…` / `NS_NW_PIC_FORCE=…` | `[PIC]` |
| Inject SCC RX bytes | `NS_SCC_RX_INJECT=…` | SCC log |
| Trace OpenFirmware client-interface | `NS_OFCI_TRACE=1` / `NS_M18_OFCI_TRACE=1` | `[S2B-OFCI]` |
| Serve real disk bytes via OF `open`/`read`/`seek` (World A) | `NS_M18_DISK_SERVE=1` with required backing volume `NS_M18_DISK_ISO=…`; omission is fail-loud and never selects a default System ([#975](https://github.com/khawkins98/NewSheep/issues/975)) | `[DISK-OPEN]` / `[DISK-SERVE]` / `[DISK-MEDIA-MISSING]` |
| Register the `dev_ata` PIO IDE model (`0xF3020000`, World B / post-park) | `NS_M18_DEV_ATA=1` (image `NS_M18_ATA_IMAGE=…`) | `[OFCI-ATA]` (the registration printer; `[DEV-ATA]` is not emitted). Model and tests: [`DEV-ATA.md`](DEV-ATA.md) |
| Did an emulated CD/disk read fail, return short, or raise a non-benign SCSI sense, even in a run that was later killed? | always on ([#2524](https://github.com/khawkins98/NewSheep/issues/2524)), no switch | `[ATAPI-ERR]` / `[ATA-ERR]` at the moment of the event: `read-error`, `write-error`, `check opcode=… sense=…`, `host-read-fail … errno=`, `short-read … zero_filled=`. First 3 per class, then one `further … suppressed` line; totals are in the teardown `[ATA]`/`[ATAPI]`/`[ATAPI-SHARED]` lines (`nonbenign_chk`, `proc_short_rd`, `proc_short_zero_B`, `proc_host_rd_fail`). Data-command lines (READ(10)/READ(12)/WRITE(10)) also carry `req_lba=… req_len=…` decoded from the CDB; `cur_lba=` is the previous transfer's position. Silent for the benign senses every passing boot produces: 6/28/00 after a media insert, 2/3A/00 on an empty drive (both only for non-data commands; a data command refused with either prints, except NOT READY on a drive that has never moved a block), 5/20/00 for the unmodelled capability probes GET CONFIGURATION (0x46), READ DISC STRUCTURE (0xAD), REPORT KEY (0xA4) and SET CD SPEED (0xBB, sent to the empty drive once per installed-target boot). Any other unsupported opcode prints its opcode. A short read is still zero-filled and returned as success to the guest; the line only makes it visible. Absence of a line covers only these emulator-side events, not guest-side causes such as installer buffers or a full target volume |
| Did the guest reset the ATA bus, or did the disk refuse a READ/WRITE, during a run that was later killed? | always on ([#2524](https://github.com/khawkins98/NewSheep/issues/2524)), no switch | `[ATA-ERR] srst after-io io_since_prev=… cmd=…` when the guest soft-resets the shared ATA/ATAPI taskfile (Device Control SRST) after the channel moved data since the previous reset; `cmd=` is the command the reset interrupted (0x00 = idle). `[ATA-ERR] abort cmd=… reason=past-end\|no-backend\|no-medium\|bad-chs\|read-only` when READ/WRITE SECTORS is refused. Same first-3-then-suppressed rule; totals in the teardown `[ATA]` line (`proc_srst` counts every reset edge, `proc_srst_after_io`, `proc_data_abort`). Silent: init-time resets before any data moves, and refusals of opcodes the device does not implement (those stay in `bad_cmd`). A reset line does not say why the guest reset; a driver re-initialising the bus for its own reasons looks the same. `[ATA-ERR] abandon pending=ata-read\|ata-write\|packet-data\|packet-cdb op=… new_cmd=… next_lba=… blocks_left=… fifo=…` when a Command write lands while a medium-data transfer is still pending: the model never shows BSY, so a guest ATA Manager that gives up on a transfer and issues its next command leaves only this line (or an SRST line). `[ATA-ERR] unsupported-after-io cmd=… feature=… packet_dev=…` when a command is refused as unsupported (ABRT) after the channel has moved data (DEVICE RESET 0x08 to the packet device is accepted since [#2658](https://github.com/khawkins98/NewSheep/issues/2658), and since [#2661](https://github.com/khawkins98/NewSheep/issues/2661) whatever `NS_M18_ATA_POWER_CMDS` says). Excluded because every passing boot sends them (golden 2026-10-22): SET FEATURES (0xEF; features 0x99/0x88 on the disk, 0x03 on the CD) and IDENTIFY DEVICE (0xEC) to the packet device; they are counted in `proc_sf_refused` / `proc_idpkt_refused`. Totals: `proc_abandon`, `proc_unsup_after_io`. Neither line says why the guest acted. `[ATA-ERR] irq-cleared-before-iack dev=… pending_owner=disk\|cd\|unknown owner_dev=… cmd=… op=… status=… pc=… pc_kind=block\|arch pic_0d=r:…/i:…` ([#2604](https://github.com/khawkins98/NewSheep/issues/2604)/[#2524](https://github.com/khawkins98/NewSheep/issues/2524)) when a Status read clears an asserted INTRQ while OpenPIC source 0x0d has had no IACK since that edge: level-sensitive 0x0d then drops and the completion interrupt is never taken. `dev=` is the device selected at the read, `pending_owner`/`owner_dev` the device that raised it (they differ in the cross-device case), `op=` the CDB opcode when `cmd=0xa0`, `pc=` a guest PC whose `pc_kind=` is `block` (last dispatched JIT block, published when an instrument such as the access ring arms it) or `arch` (architectural PC, may lag inside a JIT block); neither is the exact read instruction. Total `proc_irq_cleared_before_iack`, also live as `clr:` in the `[HB] ata=` suffix. A driver polling Status with interrupts masked at the CPU produces the same line legitimately; no registered PIC means no receipt (UNMEASURED, not 0). Not covered: the standalone `dev_atapi.cpp` device |
| Did a disk or CD regression come from a default-on ATA/ATAPI fidelity change? | default on; `NS_M18_ATA_PER_DEVICE_INTRQ=0` ([#2614](https://github.com/khawkins98/NewSheep/issues/2614)), `NS_M18_ATA_POWER_CMDS=0` ([#2618](https://github.com/khawkins98/NewSheep/issues/2618)) and `NS_M18_ATAPI_DMA=0` ([#2623](https://github.com/khawkins98/NewSheep/issues/2623), PIO-only CD) each roll one back | Once per process at the first AtaReset: `[ATA-INTRQ] per-device\|shared`, `[ATA-PM] on\|off`, `[ATAPI-DMA] on source=default` (silent when `=0`); any other value prints `REFUSED`. Try the matching `=0` first; each catalogue entry names its limits. `NS_M18_ATA_POWER_CMDS=0` does not roll back packet DEVICE RESET, which stays accepted so that wake from sleep works ([#2661](https://github.com/khawkins98/NewSheep/issues/2661)). |
| Did a JIT guest load or store past RAM get absorbed instead of killing the emulator? | default on ([#2627](https://github.com/khawkins98/NewSheep/issues/2627)); `NS_PAST_RAM_UNASSIGNED=0` restores the fatal SIGSEGV | `[PAST-RAM] unassigned load\|store size= ea= -> read 0\|dropped guest_block= cpu_pc= total=` (rate-limited), or `[PAST-RAM] NOT CLAIMED reason=`. Guest VM off and JIT register-offset forms only; interpreter accesses stay fatal. A claim means the guest read 0 where real hardware has no memory, not that the guest is healthy. |
| Did the keyboard ring refuse or defer a key, especially a key-up, in a run that was later killed? | always on whenever the ring was used ([#2563](https://github.com/khawkins98/NewSheep/issues/2563)), no switch; `NS_ADB_KEY_TRACE=1` adds per-event lines | Exit lines (registered with `atexit` on first use, so a SIGTERM-drained harness timeout still prints them): hardware/NewWorld-bridge ring `[ADB-KEY] summary attempted= enqueued= delivered= overflow= reset_discarded= pending= peak= conserve= trace_lines= reset_lost_up= deferred_up= flushed_up= coalesced_up= owed_up= owed_reset=`; legacy HLE ring (pre-bridge, OldWorld) `[ADB-HLE-KEY] summary attempted= enqueued= delivered= overflow= lost_up= pending= peak= conserve= deferred_up= flushed_up= coalesced_up= owed_up=`. Both rings hold 64 slots (63 usable). A key-up that finds the ring full is owed and queued when a slot frees, so `overflow=` counts refused key-downs only; `reset_lost_up` counts key-ups discarded by a bridge mode change. A clean summary does not show that the guest's keyboard driver processed every delivered key |
| Was a delivered key or mouse report posted before the guest finished the previous packet ([#2565](https://github.com/khawkins98/NewSheep/issues/2565))? | always on whenever the NewWorld ADB bridge polls, no switch; `NS_ADB_KEY_TRACE=1` adds up to 64 `[ADB-TAIL] event=post|retired-without-dispatch pkt= dev= code= edge= key_seq=` lines (`key_seq` is the `[ADB-KEY] phase=deliver seq=`) | Exit lines beside `[CUDA]`. Device: `[CUDA-TAIL] checked= in_tail= stolen= opens= closed=read:/tx: open= in_tail_pkts= stolen_pkts=` -- `in_tail` counts autopoll posts made after the previous packet's last byte but before the ROM's next idle SR read; `stolen` counts byte 0 of such a post served by that read. `opens == read + tx + stolen + open` is the conservation check. Bridge: `[ADB-TAIL] summary checked= dequeue_before_retire= retired_without_dispatch= in_tail_posts= arm=retired:/outstanding: outstanding_now= last_pkt=` -- before-retire means the previous post's request (`G+0x34`) was still armed at the next tick that posted; retired-without-dispatch means `G+0x1a` was not the adapter's `0x02`. The counters are observation only. Since the [#2565](https://github.com/khawkins98/NewSheep/issues/2565) fix the same summary carries the retire gate (`NS_ADB_RETIRE_GATE`, default on, `=0` off): `gate=on|off|on-unarmed deferred= deferred_pending= retire_timeouts= max_streak=`, and `[CUDA-TAIL]` ends with `deferred=` (polls the device withheld on an idle transport). With the gate on, `in_tail`, `stolen` and `dequeue_before_retire` should read 0 except for counted `retire_timeouts` releases, each announced once by `[ADB-BRIDGE] retire-timeout`. The gate is unarmed until the first retirement, so the first packet pair of a session is unguarded; [#2959](https://github.com/khawkins98/NewSheep/issues/2959) (`NS_CUDA_TAIL_ATTN`, default on, `=0` off) makes an in-tail post on the active transport safe by holding its IFR.SR announcement until the tail read: `[CUDA-TAIL]` then ends with `attn=deferred:/read:/superseded:/timeout: attn_mode=deferred|immediate`. An `in_tail` post with `attn=deferred:N/read:N` survived; with `attn_mode=immediate` it is the 2026-11-12 shutdown-stall precondition. Not established: that the tail-closing read is ROM `0x500092c6` (no guest PC), the retire site (`arm=retired:0` exposes a wrong guess), or that a dispatched packet changed KeyMap. Sub-tick retire+repost is invisible to the bridge half |
| Did a host Shut Down/Restart request reach the dialog, or did the Power press become a Command-Power NMI (MicroBug)? | always on ([#2562](https://github.com/khawkins98/NewSheep/issues/2562)), no switch | `[POWER-RECEIPT] when=request\|waiting+20s..+80s\|confirmed+20s..\|exit-quit\|exit-atexit kind=shutdown\|restart t= phase= KeyMap= mods= BFF= C2C= AF0= MacJmp= SysErrPC= SysErrSR= r24= r24_microbug= verdict=none\|microbug-nmi\|nmi-debugger fw= app=''` at the request and from the JIT heartbeat every 20 s (at most four) while no dialog has appeared; since [#2569](https://github.com/khawkins98/NewSheep/issues/2569) also from the heartbeat at `confirmed+20s` and then every 30 s (at most eight) while the action key has been sent but the guest has not powered down, and once at process exit (`exit-quit` from `Quit()`, `exit-atexit` on the `NS_TERM_DUMP` SIGTERM drain) when a request was never acknowledged. A passing shutdown prints no post-confirm or exit sample; a SIGKILL prints none, so absence is unprinted, not "no stall". `fw=` is FrontWindow `[$9D6]` and `app=` is CurApName `[$910]` (the current process, not necessarily the dialog owner); a refused read prints `UNREAD`; `[POWER-RECEIPT] modifier-release keys=…` when held modifiers (Caps Lock excluded) were released before the Power key; `UNMEASURED` when a low-memory read is refused. `microbug-nmi` = NMI latch `$C2C` bit 7 and SysError flag `$BFF` bit 7 set with `MacJmp [$120]==0`. `AF0=0000` does not rule MicroBug out (it clears `$AF0` on entry), and `r24_microbug=0` is a sample, not evidence against it. Observation only; heartbeat lines are absent under `NS_JIT_NO_HEARTBEAT` or without the JIT; ROM addresses decoded on v02.27/v02.28 only. Harness reading: [TESTING](../../docs/TESTING.md) |
| Was host audio silenced for an automated Shut Down/Restart dialog? | default on ([#2561](https://github.com/khawkins98/NewSheep/issues/2561)); `NS_QUIET_SHUTDOWN=0` opts out | `[BOOT] quiet shutdown: audio output muted for Power-key dialog` at the Power press; `[POWER-RECEIPT] microbug-nmi: host quiet released (#2561)` when MicroBug means no dialog will come. Host output only (`audio_set_host_quiet`); the guest's own mute and volume are untouched. No line is printed when the quiet is released on the normal paths (dialog cleared, cancelled, paused for manual input, or reset) |
| ~~S40.2 in-ROM `$AA5A` CFM-connect vehicles~~ (REMOVED 2026-07-07 — the park was the JIT `vperm` bug, not a CFM producer gap; code in `git show fbaa421da`, technique in `docs/archive/2026-07/planning/newsheep/2026-07-07-aa5a-instream-cfm-connect-technique.md`) | — | — |

### Harness / test / single-opcode
| Your question | Reach for | Emits |
|---|---|---|
| Classify both operands at one authenticated native-copy entry, without observing the later copy | `NS_M18_NK_COPY_ENTRY_TYPED=1`, with admitted entry audit and chaining disabled; [entry-only limits](#nk-copy-typed-entry-disposition) | `[NK-COPY-TYPED]` selection/capture/walk/closure; no live qualification claimed |
| Run one opcode vector | `NS_TEST_HEX=…` (+ `NS_TEST_JIT=1`) | REGDUMP |
| Run a vector file | `NS_TEST_HEX_FILE=/path` | REGDUMP |
| Capture an alignment interrupt from an LE vector (DAR/DSISR/SRR0/SRR1/MSR into r20-r24, resume at SRR0+4) | `NS_TEST_ALIGN_STUB=1` with `NS_TEST_MSR` (IP=0) and `NS_PPC_LE_MODEL=munge`; lane `jit-test/run-le-mode.py` | `[EXC-TEST] alignment capture stub at physical 0x600`, then REGDUMP |
| Force interpreter (⚠ gates only the `skip_jit` decode-block lane, not `do_interpret`; aborts with `[GUEST-IJIT] FATAL route requested while NS_USE_JIT=0` on VM-on post-publish, [#1938](https://github.com/khawkins98/NewSheep/issues/1938)) | `NS_USE_JIT=0` | — |
| Differential interp-vs-JIT verify | `NS_JIT_VERIFY=1` (+ `NS_JIT_VERIFY_PC=LO:HI`) | `[VERIFY]` (EXTREMELY slow) |
| Disable block chaining / ROM JIT (bug isolation) | `NS_JIT_NO_CHAIN=1` / `NS_JIT_NO_ROM=1` | — |
| Restore dispatcher exits for links beyond B range (bug isolation) | `NS_JIT_CHAIN_VENEER=0` | `[JIT-CHAIN-VENEER]` |
| Trace compile decisions and the exact PPC source word for one block | `NS_JIT_DEBUG_PC=<hex>` | `JIT-DBG`, including `source +OFFSET op=WORD (opc=… xo=…)` before codegen |
| Dump emitted ARM64 for a block | `NS_JIT_DUMP_ARM64=<hex>[,<hex>…]` | `[JIT-DUMP-ARM64]` |
| Attribute an unhandled generated-code memory fault | automatic when the host PC is inside the JIT cache | `SIGSEGV` plus `a64-insn` and `a64-regs x0/x1/x19/x20`; absent for non-JIT PCs |
| Map a stochastic fatal JIT access to its compile-time PPC word | `NS_JIT_FATAL_MAP=1` | `[JIT-FATAL-MAP] ARMED` at launch, then `MAPPED source=… op=… interval=…` or explicit `UNMEASURED` on a fatal JIT fault. Default off; retains at most 64 MiB of live-block source/native intervals plus exact integer byte/halfword/word native-load sites; adds no generated instructions and reads no guest memory in the fault handler. `[JIT-FATAL-LOAD]` uses the saved Mach context to report the native guest EA, cached PPC base/index GPR values from x21–x28, and an EA arithmetic check. Uncached values, update forms, multi-load bases, unsupported opcodes, and faults in routing prefixes report UNMEASURED. This captures the failing JIT execution without forcing interpretation, but does not identify the pointer's earlier producer. Source intervals establish translation ownership, not PPC retirement. Prologue/tail, invalidated or unregistered blocks, and cap/allocation misses are UNMEASURED. |
| Which indirect branch first enters the unbacked VM-off gap? | `NS_JIT_GAP_TARGET_ONCE=1` | `[JIT-GAP-TARGET] ARMED` then at most one `OBSERVED lane=… pc=… op=… raw_lr=… ctr=… target=… taken=1` for a taken `bclr` or `bcctr` target in `[0x51000000,0x68000000)`. Native `bclr` and the shared interpreter handler, including JIT bridge fallback, are covered. `raw_lr` is before LK; `ctr` is after any BO decrement. This identifies the immediate transfer, not the writer of LR/CTR, the first wild target outside this gap, or a guest/JIT cause. In VM-on, gap addresses can have different translation ownership; do not infer invalidity from this receipt. Default off; an armed run without `OBSERVED` does not establish that relevant execution occurred. |
| Which value did the late installer pointer chase load before its byte-load fault? | `NS_JIT_POINTER_CHASE_ONCE=1` | `[JIT-POINTER-CHASE] ARMED`, exact relocated four-word loop `818c0000,892c0004,712900ef,4082fff4`, `MATCH` compile cardinality and `FIRST-EXEC` native liveness. The native guard calls the helper on first execution and when `lwz r12,0(r12)` yields a pointer whose wrapped `+4` byte lies outside configured RAM; valid intervening hops skip it. At most one `OBSERVED` gives native source EA, post-REV result, cached r12, `r3`, LR and sample ordinal before `lbz`. Sampled calls read four source bytes only if the full cell is in backed RAM and the native base matches that backing; otherwise `source_cell=REFUSED`. HISTORY retains up to 16 sparse sampled rows and the first sampled byte/result mismatch. Native hop count, intervening source mismatches and the pointer writer remain unmeasured. It is default off and changes timing in the matched block. Byte agreement proves the cell held that value at observation time, not who wrote it or whether another arm has the same cause. A packaged install arm also forwards `NS_TERM_DUMP=1` so a copy-timeout SIGTERM can emit the terminal summary; require `[TERM-DUMP]`/`[DUMP-DONE]` to claim that summary survived. A match without `FIRST-EXEC`, or execution without an invalid result, is inconclusive about the original stochastic fault; copy completion is separate. |
| JIT generated-body + honest full-dispatch profiler | `NS_JIT_PROFILE=1` (+ `NS_JIT_PROFILE_PC` / `NS_JIT_PROFILE_DISASM`) | `[JIT-PROFILE…]`, `[JIT-DISPATCH-PROFILE]` |
| Time a relocated CFM routine and disassembly-derived follower | `NS_JIT_TARGET_WORDS=W,… NS_JIT_TARGET_WORDS_FOLLOW=DELTA` | `[JIT-TARGET-WORDS]` |
| Retain the last 16 pre-body entries to an exact relocated JIT block for a fatal fault | `NS_JIT_TARGET_WORDS=… NS_JIT_TARGET_WORDS_FOLLOW=0 NS_JIT_TARGET_WORDS_QUIET=1 NS_JIT_TARGET_WORDS_ENTRY_RING=1` | `[JIT-TARGET-ENTRY] ARMED` and ordered `pc/r3/lr/r1/r2` records on a fatal native JIT fault or a classified interpreter guest-fetch fault. The exact PPC signature must be checked against the guest code first. The ring is default off and reads no guest pointers; its fatal header reports signature match count and overwrite count. In the [#2107](https://github.com/khawkins98/NewSheep/issues/2107) retained JIT fault path, the nine-word match starts at block `0x004a6a44`, after the function's `cmpwi r3,0; bne` at `0x004a6a30`; those preceding words do not write r3. Only if those bytes recur does the block pre-body r3 also represent the function's incoming r3. One observed match is necessary for identity, but does not prove the earlier producer of r3 or correct JIT state. Multiple matches or no entry hits are inconclusive. At an interpreter fetch fault, retained rows are historical and do not identify the wild-fetch producer or establish adjacency to the fault. |
| Per-target direct-chain registration/live state | `NS_JIT_CHAIN_WATCH=PC[,PC…]` | `[JIT-CHAIN-WATCH]` |
| Did any invalidation range touch the arena? (with RAM control) | `NS_JIT_INVALIDATION_PROFILE=1` | `[JIT-INVALIDATION-PROFILE]` |

---

## Standalone tool scripts (`SheepShaver/tools/`)

The env-var instruments above run *inside* a boot; these are the host-side scripts that drive,
score, diff, and analyze boots. All boots go through the slot protocol. New `--json` tools emit an
agent-consumable verdict (verdict + evidence + next-step hint) on stdout.

### Which tool for which question (second-level agent-first router)

The two newest tools sit above the classic env-var instruments and answer **different** questions.
Pick by what you need to know — they compose, not substitute:

| Question | Tool |
|---|---|
| **Was this run slowed by an armed diagnostic?** (JIT jump cache live or held off, and by which observer bit; check before quoting any timing) | `ss-fastpath.py boot.log` — see [JIT fast path](#jit-fast-path-is-this-run-slowed-by-a-diagnostic) |
| **How do I bound and receipt one QEMU rig run?** (exact-PID custody around one child, append-only `supervision.jsonl`, bounded stop, hard byte/line caps, early stop on elapsed seconds or an output marker — the only way to interrupt the rig before its terminal `run_probe_stage`/`capture_device_tree`/`screendump` phase; records the child's true wait status or the literal `UNAVAILABLE`, never the supervisor's own code; cannot be pointed at a PID it did not start. ⚠ **New tool ([#1232](https://github.com/khawkins98/NewSheep/issues/1232)): it did NOT produce the historical [#1151](https://github.com/khawkins98/NewSheep/issues/1151) packets and does not make them reproducible.**) | `qemu-supervise.py` |
| **Does the environment HEAVY hands the ROM point at unmapped memory?** (which Trampoline-computed pointers are unbacked; Hnfo-record field gaps) | `ss-arena-audit.py` / `ss-hnfo-diff.py` |
| **Which config gets furthest, reproducibly?** (race a gate matrix, score by boot-progress ladder, rank furthest-first) | `fleet-boot.py` |
| **Why / where in control flow?** (causation — which branch ran, which cell changed first, what instruction caused it) | Classic env-var instruments (DECODE_TRACE / WATCH / PAGED_READ / NS_DIAG_RFI_PROBE…) |

**Rule of thumb: fleet-boot = which config wins · classic instruments = why/where.** (The HEAVY-era QEMU-vs-HEAVY region-diff and trace-DB query tools were retired in [#3646](https://github.com/khawkins98/NewSheep/issues/3646).)

**When NOT to use `fleet-boot.py`:**
- It does not read guest cells (no WATCH arming) — pair with an instrumented boot for cell-level coverage.
- `program_max` / `ring_lines` come back null/0 on a hard SEGV (crash artifact, not a regression signal).
- `terminal_pc` is the last disasm-window PC, not the fault-marked instruction pointer — trust the `>` marker line in the boot log, not the field.

### Boot orchestration & scoring
| Tool | Use it to… |
|---|---|
| `ss-slot-boot.sh` | **The entry point for every diagnostic boot** — parallel-boot slot-protocol wrapper (isolated per-run prefs/logs/NVRAM/VNC; `--env` SPACE-separated). |
| `ss-reap.sh` | Reap stale slot leases (lease-aware, PID-verified; never global-pkill). **`--list`** is a read-only census of every slot — label, wrapper/parent/emulator pids and liveness, age, binary (which checkout), run dir, plus unleased emulators and live `ss-visual-capture.py` wrappers — and names the `ORPHAN-WRAPPER` case (wrapper alive, emulator gone) the reaper deliberately cannot clear. Run it before anything else on a shared host: [`../tools/README-slots.md`](../tools/README-slots.md#--list-what-is-running-and-is-it-mine). |
| `ss-visual-capture.py` | Boot through the slot protocol with VNC on and capture a timed frame series + `SCREEN-VERDICT` (0/3/4). `--pin-timeout` bounds the wait for this launch's authenticated slot lease (default 1860 s, covering the ordinary 1800 s `--exclusive` admission); `--schedule` starts after that run's VNC port is ready, so queued time does not consume t8/t480 samples. Its `--out` directory also receives the run's `boot.log`/`jit_diag.log`/`launch`/`prefs`/`verdict`, because **`boot.log` is the measurement and the slot run dir is pruned** ([#1349](https://github.com/khawkins98/NewSheep/issues/1349)); `manifest.json` records which were retained. See [slot mechanics](../tools/README-slots.md#one-arm-at-a-time---exclusive). |
| `boot-progress.sh` | Report the FURTHEST NewWorld/HEAVY boot-progress rung (L0–L5+) from a boot log — the liveness/fitness metric. |
| `fleet-boot.py` | **Race a MATRIX of boot configs** across the slot pool, score each by the ladder, rank furthest-first; `--json`. **`--ddmin` (Zeller recursion + `--target-rung/-terminal` predicate)** minimizes a failing gate cut-set to the minimal jointly-sufficient subset. *(PR [#172](https://github.com/khawkins98/NewSheep/issues/172), [#173](https://github.com/khawkins98/NewSheep/issues/173))* |
| `ss-converge.py` | **Closed-loop hypothesis driver:** propose gate-set → `fleet-boot` → `ddmin` → converged `--json` verdict (automated intervention-over-inference). *(PR [#173](https://github.com/khawkins98/NewSheep/issues/173))* |
| `nw-northstar.sh` | One repeatable NewWorld boot-progress SNAPSHOT. |
| `boot-signature.sh` | Short provenance signature for a SheepShaver boot — **and the "was this the same code?" answer**: `--compare RUN_A RUN_B` reports SAME/DIFFERENT CODE from `src_tree_hash` (the `SheepShaver/src` tree as it was on disk) and names each differing `NS_*` instrument. ⛔ Never answer it from `binary_md5`: four md5s, one tree ([#1351](https://github.com/khawkins98/NewSheep/issues/1351), [#1357](https://github.com/khawkins98/NewSheep/issues/1357)). |

`SCREEN-VERDICT: BOMB` from a masked-frame pin classifies the pixels outside the
excluded live-paint rectangle against a known bomb-dialog reference. It does not OCR
or classify text inside that rectangle. If the displayed error number matters, inspect
and retain the original PNG and report that visible text separately from the masked pin.
`SCREEN-VERDICT: BOMB` whose reason starts `DSErrCode [$AF0] veto` comes from the log, not
the pixels ([#1969](https://github.com/khawkins98/NewSheep/issues/1969)): the run's `NS_UI_AUTH=1` samples show an error code, and the reason names
the code, its onset, and the verdict the pixels would have given. A run with no UI-AUTH exit
block is read from its `AF0-LIVE` lines instead ([#2245](https://github.com/khawkins98/NewSheep/issues/2245)): an error there vetoes the same way, and
no error there is UNMEASURED, never clean.
`[UI-AUTH] kind=FIRST_ERROR_CODE index=N` retains the first sampled `$AF0=N`
with its monotonic timestamp even after the 64 ordinary state changes fill up.
The table holds 16 distinct nonzero, non-`ffff` codes per phase; a nonzero
`first_error_unstored_samples` means later new codes may be missing. These are
100 ms state samples, not a trace of every write or proof that a caught error
caused the visible alert. Samples come from two points ([#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4 stage 3b): every 4096th
C-dispatched arena block entry once 100 ms have passed, and the CPU thread's interrupt-trigger wake
in `check_spcflags` once 80 ms have passed (`[UI-AUTH] SERVICE served= service_samples=` in the
exit block). The second keeps the stride near 80-100 ms when the arena jump cache takes most arena
entries away from the dispatcher, and it also publishes the exit snapshot. Compare the timestamp with an independently observed
exception or call boundary before assigning causal order.
`[UI-AUTH] AF0-LIVE t_ms=… phase=… from=… to=…` is printed **while the run goes**, once per
change of the same readable `$AF0` sample ([#2235](https://github.com/khawkins98/NewSheep/issues/2235)), so a boot that raised an error is visible
before it exits (`sheep runs` shows it). `t_ms` counts from the first readable sample. It is
capped at 256 lines plus one `AF0-LIVE CAP` line, after which the current value is unknown
until the exit block. With no change for 60 s it prints `AF0-LIVE HOLD … value=… samples=…`,
which is what tells "unchanged" apart from "sampling stopped". When a run ends without its exit block (a TERM drain that skips the
atexit summary), these lines are the only `$AF0` record.

### Differential / oracle
| Tool | Use it to… |
|---|---|
| `qemu-rig.sh` + `qemu-mon.py` | QEMU mac99 differential boot oracle (behavioral only) + ANSI-clean monitor client. `--ladder ''` disables intermediate probes while retaining the final timeout stage/screenshot. **Two facts before you time anything against it ([#1349](https://github.com/khawkins98/NewSheep/issues/1349)):** (1) it takes **exactly ONE screendump, at `--timeout`** unless you pass `--screendump-at S[,S,...]`, which adds a series (`screen-t<NNN>.ppm`) indexed in `screendumps.txt`; (2) every second it reports — and every `t_ms` a loaded TCG plugin prints — is measured from **t0 = the QEMU launch instant**, not from when you started the script, which does unbounded pre-launch disk-clone work. Anchor an external poller on the `QEMU t0: epoch=…` line or on `run-policy.txt`'s `t0_epoch`. |
| `qemu-r24-plugin.c` + `NS_R24_REACH` | Default-off bounded same-ROM branch/state observer: at up to 16 exact QEMU-native raw-r24 targets, capture first/last `Ticks`, BootDrive word, drive-queue head, and default VCB from genuine DR callbacks. Emits per-target `[R24-REACH-QEMU]` HIT/MISS/ERROR plus a positive aggregate gate. Use `make test-qemu-r24-reach` before a boot; a bare MISS or zero without `errors=0` and positive DR callbacks is not evidence. |
| `ss-oracle-reach.py` | Sound one-shot 68k-PC reachability verdict against the QEMU oracle (`REACHED` / Finder-backed `NOT-REACHED` / `UNMEASURED`). Address worlds are explicit: only canonical Sheep/QEMU ROM windows use `ss_delta=0xafc00000`; non-ROM PCs are passed raw with no filtering. **Relocated loaded-System RAM addresses are run/config-specific and not cross-rig portable identities.** |
| `ss-trajdiff.py` + `landmarks/101.yaml` | **Control-flow FIRST-DIVERGENCE differ (the anti-re-rooting tool).** Runs the QEMU oracle + HEAVY on a shared behavioral-landmark ladder and finds the earliest landmark a working boot RAN but HEAVY did NOT — the root; downstream rows are symptoms; the interval branches are the trigger-set. Composes with the trace-DB (store landmarks = queries). Hard truth-protocol guards: a HEAVY TRUE_NEG is certified only under leader/interp-range + anchor-hit + NO_CHAIN + liveness; UNMEASURED is excluded from first-divergence (→ UNDETERMINED, names the missing measurement + recipe). `--emit-heavy-recipes` / `--lint` / `--json`. See `README-trajdiff.md`. *(applied to [#101](https://github.com/khawkins98/NewSheep/issues/101): first certified divergence = the s165 switchisa gate `0x6806c4b8`; verdict UNDETERMINED pending a QEMU pcs= plugin for the upstream ROM CFM rows)* |
| `ss-intervene.sh` | Causal intervention differential (Truth-Protocol Mechanism 4 — A/B a gate). |
| `r24-pathdiff.py` | Diff two 68k-PC (r24) execution rings; report first divergence. |
| `gdbcli.py` | Minimal gdb-remote (RSP) client for QEMU's gdbstub (PPC32 BE). |
| `ss-arena-audit.py` | **Arena-backing audit** (environment-fidelity, of-audit family) — enumerate the pointers the Trampoline computes/publishes and probe each for backed-ness (`NS_M18_PAGED_READ`; `MEASURED`=backed, `TRANSLATE-FAIL`=unbacked-nomap, `EXIT=133` SIGSEGV=unbacked identity page), flagging unmapped/wrong targets vs QEMU (all backed). `--mode live` (orchestrated ≤8 slot boots) / `--mode offline` (byte-reproducible vs `oracle-corpus/arena-backing-901/`). Answers "which env pointers HEAVY hands the ROM land in unmapped memory." Found the [#215](https://github.com/khawkins98/NewSheep/issues/215) unbacked `0x64000000` DeviceTree extent (base+end). See `README-arena-audit.md`. *(PR [#211](https://github.com/khawkins98/NewSheep/issues/211))* |
| `ss-hnfo-diff.py` | **Hnfo/NKSystemInfo field-diff** (environment-fidelity) — dump + diff the fields of the THREE distinct Hnfo records (live `0x1fdf4f00` / forge `0x68ff4f00` / KDP `0x68ffefd0` — the 44 68k consumers read the KDP one; do not conflate) vs the nkhwinfo contract; flag zero/wrong fields. The live record is well-populated; the glue-built forge is the sparse one ([#215](https://github.com/khawkins98/NewSheep/issues/215) Facet B). See `README-arena-audit.md`. *(PR [#211](https://github.com/khawkins98/NewSheep/issues/211))* |

### Analysis / decode
| Tool | Use it to… |
|---|---|
| `jit-analyze.py` | Analyze `jit_diag.log` (`diag`/`ring`/`hot` subcommands). |
| `zone_decode.py` | Self-validating Mac Memory Manager zone-header decoder. |
| `jit-diff-sweep.py` | Differential AltiVec/FP op sweep + auto-referee. |
| `altivec-xo-audit.py` | Cross-check the JIT's AltiVec + scalar-FP XO→op map. |
| `ss-ram-corruption-scan.py` | Zero-boot exit-RAM scan for lazy-switch damage: `splat` (vector-register splat rows fitted to their source, [#2051](https://github.com/khawkins98/NewSheep/issues/2051)/[#2044](https://github.com/khawkins98/NewSheep/issues/2044)), `fp8` (`{x,0,TB-double}` units by owning block, stack frames excluded, [#2053](https://github.com/khawkins98/NewSheep/issues/2053)), `heap` (SysZone integrity and where the stamps land, [#2056](https://github.com/khawkins98/NewSheep/issues/2056)), `lanefit`, and `extent`. See [Exit-RAM lazy-switch signatures](#exit-ram-lazy-switch-signatures-ss-ram-corruption-scanpy-205120532056). |

### Gates / regression / staleness / truth-protocol
| Tool | Use it to… |
|---|---|
| `cfm-contract-gate.sh` | [#101](https://github.com/khawkins98/NewSheep/issues/101) CFM-publish contract ACCEPTANCE gate (poke-immune, TDD-for-the-fix). Offline: `--log FILE`. Live, UNRUN for this documentation change: pass exactly one explicit owner, preferably `--profile NAME` (through `sheep boot`, which resolves logical assets and makes the private writable-media copy), or low-level `--prefs FILE` (through the slot wrapper, which copies each `disk` image into the run directory). The prefs route removes inherited `NS_M18_ATA_IMAGE` at the wrapper process boundary and refuses that variable in `--env`, so its private disk line cannot be silently replaced. Live mode refuses an omitted or conflicting owner; neither route reads the user's prefs. The profile/prefs must name the intended ROM, VM setting and medium. A launcher-produced log is admitted only with exactly one matching slot completion receipt: a clean exit, or `TIMED_OUT=1` for the intended observation window; a nonzero exit without timeout is UNMEASURED. This receipt authenticates launch completion and log ownership, not guest correctness. Explicit offline `--log FILE` remains caller-authorized input and needs no live receipt. |
| `make e2e-newworld` | NewWorld Finder lifecycle gate; behavior-level successor recommended by [#2093](https://github.com/khawkins98/NewSheep/issues/2093) from a same-tip Finder PASS. It does not assert the retired smoke's ring marker or establish same-arm equivalence. |
| `check-build-fresh.sh` | Fail-loud staleness guard for the SheepShaver binary (the stale-base trap). |
| `check-addresses-tsv.sh` | Validate semantic address records, generated views, and the compiled `ns_m18_symbolize()` consumer path. |
| `ss-heap-soak.sh` | N-run determinism harness for the heap/registry frontier. |

### ROM / staging
| Tool | Use it to… |
|---|---|
| `rom-patch-sizing.py` | Size the `PatchROM()` effort for a new NewWorld ROM (offline). |
| `rom-inspect/rom-inspect --compat-plan` | Build [#391](https://github.com/khawkins98/NewSheep/issues/391)'s immutable ROM/Trampoline/allocation plan offline, seal it to the full decoded image/container/profile context, then recheck and atomically apply all accepted writes to an ephemeral private image. Aggregates missing/ambiguous/schema/preimage/branch/overlap refusals without launching, changing, or writing the input ROM. `COMPLETE`/`COMMITTED` remain offline verdicts, not a boot verdict. |
| `extract-toolbox-parcels.py` / `gen_min_ndrv.py` | Toolbox parcel staging / minimal `ndrv` PEF emit (Track A). |

> **Maintenance:** when you add a `SheepShaver/tools/` script, add a row here (in its tool's PR),
> the same way a new `NS_*` gate gets a Catalog row. This table is the single tool-discovery entry
> point — keep it current or the capability is invisible (the failure mode this whole doc exists to prevent).

---

---



> ## ⛔ `NS_PROBE_PC` COUNTS DISPATCHED BLOCK ENTRIES, NOT EXECUTIONS — RETROACTIVE
>
> **Any past reading of a ZERO on an interior probe address is suspect.** Measured 2026-09-03
> (`docs/archive/2026-11/newworld-boot/I1151-NATIVE-CALLOUT-5018792C.md` §13): `0x50187a04` reads **0** on the very
> arm that returns from its enclosing function **62,813 times**.
>
> It under-counts **two** ways — through **block chaining** and through **fall-through**.
> `NS_JIT_NO_CHAIN=1` fixes only the first, so a no-chain run is *not* a clean count either. A probe
> PC that is not a block leader may never be dispatched as one even while the instruction executes
> constantly.
>
> **Use it for:** state at an entry that you have confirmed is a block leader. **Do not use it for:**
> proving an address is never reached. ⛔ **`[PROBE-SUM]` DOES NOT FIX THIS** (corrected 2026-09-03):
> `ns_probe_summary_atexit()` prints the same `p.visits`, and the `0x50187a04 visits=0` that exposed
> the defect *was* a `[PROBE-SUM]`. It removes the log-sampling problem only, not the
> dispatched-vs-executed one. There is currently NO variant of this probe that can prove an
> interior address is unreached. ⚠ `@always` silently falls back to log
> sampling when given no `:field` list. ⚠ `[WATCH] pc` is likewise **block-entry granularity** — it
> is not the writing instruction, and reading it as one made a routine's own `CompareAndSwap` look
> like a third-party lock holder.
>
> ## ⛔ A DEFAULT-OFF GATE ROUTED THROUGH `MachineFrontierGate()` IS SILENTLY UNARMABLE
>
> `MachineFrontierGate()` resolves **only names in the `k_graduated_gates` DEFAULT-ON catalog** and
> **returns false for everything else**. So a new **default-off** gate routed through it can never be
> armed — and it fails **silently**: the run looks armed, produces no receipt, and reports the
> unarmed behaviour as a result.
>
> Measured 2026-09-03: three boots reported "armed and inert" **with no `[NK-IMAGE-BANK]` line in the
> log at all**. They were caught **by the missing receipt, not by the outcome**, and discarded.
>
> **The rule: every gate must print an arming receipt, and a run with no receipt is a
> NON-MEASUREMENT — not evidence the gate did nothing.** Check the arming path a new gate actually
> takes; do not assume the frontier helper covers it.

> ## ⛔ `NS_M18_FRAME_WATCH_TOP` — A THRESHOLD BELOW THE FRAME REPORTS A FALSE ZERO
>
> `NS_M18_FRAME_WATCH_TOP` splits records into FOREGROUND and DEEP by distance from an `A7` latch.
> **If the threshold is smaller than the watched routine's own stack frame, the routine's own
> execution is classified DEEP and FOREGROUND reads zero.** Measured 2026-09-03: the routine at
> `0x002d13ce` has a ~490-byte frame, and at the then-default `TOP=64` two independent lanes
> concluded its `rts` "never executes". **It does.** Same band, same arm, same run:
>
> | `TOP` | FOREGROUND | DEEP |
> |---|---|---|
> | 64 | **0** | 1167 |
> | 1024 | **726** | 495-501 |
>
> **Set `TOP` from the frame depth of the routine you are watching, not from habit**, and report the
> value with every result. Any `FOREGROUND n=0` taken at `TOP=64` on a PC deeper than 64 bytes into a
> call chain is a **NON-MEASUREMENT** — it voided eleven zeros in one document.
> Full receipts: `docs/archive/2026-11/newworld-boot/I1151-REGION-WALK-CLEARED.md`.
>
> ★ This was the **fourth** instrument artifact to produce a false "never happened" in a single
> night, after the `block_observers` family (twice) and the `r24` word+2 convention. **The pattern is
> always a threshold or hook boundary the analyst did not check against the thing being measured.**

> ⛔ **`lane-visibility-audit.py` CANNOT SEE `NS_PROBE_PC`.** It is inline in `powerpc_cpu::execute`
> rather than a named function, so it appears in neither the 30 derived instruments nor the
> 130-symbol unreviewed backlog. **The audit printing "all 30 match" is not a statement about
> `NS_PROBE_PC` at all** — one of the most-used instruments in the tree is outside its universe.
> Derive its lane by hand and say that you did.


> **Note (2026-08-04):** 1 commit hash cited below names pre-rewrite commits and no longer resolve. History was rewritten to strip AI-attribution trailers ([#491](https://github.com/khawkins98/NewSheep/issues/491)); content is byte-identical but every SHA changed. The hashes are kept as historical labels — prefer the `#NNN` issue and PR references. See [`docs/README.md`](../../docs/README.md).

Developer reference for the live diagnostics emitted by SheepShaver on macOS arm64
(`ppc-cpu.cpp` + `jit-heartbeat.hpp`). The complete `NS_*` knob record set is
[`DIAGNOSTIC-INDEX.md`](DIAGNOSTIC-INDEX.md); the diag-log env vars are in §"Diagnostic
environment variables" below; the analysis tool is `SheepShaver/tools/diagnostics/jit-analyze.py`.

The default-off [#958](https://github.com/khawkins98/NewSheep/issues/958) direct-access packet spike uses
`NS_M18_ATAPI_KIND=zip` together with `NS_M18_ATAPI_DEVICE=1` and a private writable
`NS_M18_ATAPI_IMAGE`. Device 1 is required by the captured PowerBook6,4 topology.
It is a transport/discovery diagnostic, not a supported media control: the current
Mac OS 9.2.1 run discovers it and reads 40 logical blocks through PACKET commands, but
there is not yet a secondary-volume mount observable or product-level acceptance. See
[`2026-08-13-958-atapi-zip-spike.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-13-958-atapi-zip-spike.md).

> **▶ START HERE to PICK a tool:** use this manual's question-keyed selection guide, then
> [`DIAGNOSTIC-INDEX.md`](DIAGNOSTIC-INDEX.md) — the generated `NS_*` source-name record view
> (discovered controls and source evidence; semantic fields may remain unaudited). This page is the *deep* reference (curated headline matrix +
> load-bearing blindspots + verification workflow); the index is the *wide* one (full coverage).
> If you're asking "what tool answers question X?", go to the index first, then come back here
> for the blindspot detail.


### ⛔ `[PROGRESS hwm]` MEASURES WHICH LANE IS RUNNING, NOT GUEST PROGRESS

`ns_progress_hwm_record` is called from exactly TWO sites in `ppc-cpu.cpp` (they were `:31457`
and `:32205` when this was written; **line numbers in this file DRIFT — derive them with
`python3 SheepShaver/tools/diagnostics/lane-visibility-audit.py`, do not trust the digits**), both inside `if (block_observers)` guards at the **LEGACY-JIT block-entry dispatch sites**. The
same guards carry the whole `block_observers` family: the r24 RING, the REACH latch,
a7trace, the NR/CFM/driver censuses, wildtrap, excentry, nulltarget, `[HB]` and `ticks_guest60`.

**Generalize it — this is a RULE, not a per-instrument caveat.** An instrument hosted only in
the legacy-JIT lane cannot report anything after `[NW-VM-SHADOW] INSTALLED`, and **its zero is a
NON-MEASUREMENT, not a finding.** At least sixteen instruments have died to this one rule,
rediscovered separately each time. Before quoting ANY silence across the publish, run
`python3 SheepShaver/tools/diagnostics/lane-visibility-audit.py` and read the per-instrument table below;
before quoting a number, arm a positive control. **The one 68k observer that does survive the
publish unconditionally is the r24 STREAM** (`NS_DR_R24_STREAM` / `r24stream_emit`) — its
interp-lane call site sits before the `other_scope` gate, so unlike `NS_M18_REACH` it needs no
`NS_M18_VM_POSTPUBLISH_RECEIPT`. The r24 RING (`r24ring_record`) does NOT survive. Prefer the
stream whenever a measurement spans the publish.

The VM-shadow publish routes non-arena PPC to the canonical instruction JIT and the arena to
`do_interpret`, and the legacy JIT then compiles nothing (`blocks=1, comp=0`, measured). **So all
of those instruments stop accumulating at the publish** -- i.e. throughout the regime issue [#1151](https://github.com/khawkins98/NewSheep/issues/1151)
lives in.

**Proof by contradiction (2026-09-02):** with the depth-1 EmulOp bridge armed, a demoted arm
reaches `program_max=8` and makes **619 syscalls** while `[PROGRESS hwm]` still prints **0**. Real
progress, zero on the meter. A cross-arm hwm difference is a LANE difference.

For progress across the publish use `NS_M18_BOOT_LADDER=1` (documented as reaching all five
engines) or the device-layer ATA counter in `dev_ata.cpp` (engine-blind). Since [#3161](https://github.com/khawkins98/NewSheep/issues/3161),
device-access traces (`NS_PIC_TRACE`, `NS_M18_ATA_TRACE`, `NS_M18_ATA_CMD_RING`,
`NS_M18_ATA_ACCESS_RING`, `NS_VIA_TRACE`) record the exact issuing guest instruction PC
resolved from the active MMIO access path (`ns_device_access_guest_pc`) rather than the
retired `ns_jit_last_block_pc` block-entry tracker (older logs pre-[#3161](https://github.com/khawkins98/NewSheep/issues/3161) carried block-entry PCs).


## ⛔ Standing instrument corrections (2026-09-02, [#1151](https://github.com/khawkins98/NewSheep/issues/1151)) — read before trusting old data

These five corrections were paid for in session time. The first one **voids measurements already
taken and written down elsewhere**; the rest are silent-blindness or stale-constant traps.

1. **`NS_M18_REACH` is NOT a post-VM-shadow-publish survivor.** After `[NW-VM-SHADOW] INSTALLED`
   it only works when **`NS_M18_VM_POSTPUBLISH_RECEIPT=1`** is also armed: its two unconditional latch
   sites live in the legacy dispatch loops the publish routes away from, and the post-publish
   arena copy in the `interp` lane is gated on `if (other_scope)`. (Cited as `ppc-cpu.cpp:31464`,
   `:32212`, `:33219` when written; those numbers have since DRIFTED — resolve the current sites
   with `python3 SheepShaver/tools/diagnostics/lane-visibility-audit.py`.)
   **Every 68k reach measurement taken across that publish without the receipt armed is a
   NON-MEASUREMENT** — an unarmed `MISS` proves nothing. Proven same-binary, same-medium, one
   variable: receipt off reproduces a whole published "missing selectors" difference set; receipt
   on dissolves it, boot outcome unchanged (ledger row `1151-SELECTOR-WRITERS-ABSENT`).
2. **`store_tracedb.h` is INTERPRETER-ONLY.** Its zeros over JIT-served stores are **blindness,
   not absence**. For arena/JIT stores use the JIT-arena seam (`NS_M18_TRACEDB_JIT`,
   `arena_tracedb.h`). A "no writer found" verdict from the interp seam alone is uncertified.
3. **SDR1 is not the constant older notes carry.** On the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) lane it reads **`0x0fe0001f`**,
   not the `0x1fe0001f` recorded across the 2026-06 archive. **Re-read SDR1 per run** (and derive
   KDP from the value you actually read) rather than carrying either constant.
4. **`ss-slot-boot.sh` returns result lines OUT OF LAUNCH ORDER under concurrency.** Map RUNDIR to
   arm by reading `<RUNDIR>/launch` (`binary=`, the gate vars) — **never** by label or by recency.
5. **`--profile heavy-finder` no longer reproduces the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) VM-on park** (the 2026-09-02 v02.24
   default-baseline flip). Use **`heavy-finder-v0227`**. A run that silently boots the other
   baseline is a confound, not a negative result.

## Canonical one-step PowerPC instruction fetch (`NS_GUEST_INSTRUCTION_MMU`)

`NS_GUEST_INSTRUCTION_MMU=1` is the default-off, correctness-first instruction-fetch
route for the exact sealed v02.27 runtime. The parser accepts the literal value `1` only;
unset, empty, `0`, and every other spelling leave the existing fetch engines selected.
The production route additionally requires the committed `RomCompatIsV0227()` contract.
An environment value is user intent, not ROM-family or address-realm authority.

When the request and runtime authority agree, every current PowerPC PC is submitted as a
realm-native Effective `PpcFetch`. With `NS_GUEST_INSTRUCTION_A64` unset or `0`, the CPU
bypasses DynGen, the generic decoded-block cache, and AArch64 lookup/compilation, then
executes at most the one authenticated opcode returned by the canonical transaction. A
prepared ISI publishes SPRG1/SPRG2, SRR0/SRR1, and architectural MSR before committing the
handler PC last. The failed opcode and a previously decoded sequential tail do not execute.
`rfi` returns to SRR0, where the next loop iteration performs a new canonical fetch.

On AArch64, exact literal `NS_GUEST_INSTRUCTION_A64=1` is a second default-off intent. It
has no effect without `NS_GUEST_INSTRUCTION_MMU=1`, the same sealed exact-v02.27 authority,
and an enabled JIT runtime. The CPU still bypasses every PC-only decoded/JIT cache. Instead,
one private live session authenticates the current-PC fetch, supplies only contiguous
same-page candidate words through a read-only compiler callback, closes CPU/PML/route/PTE/
endpoint evidence, and emits one immediate-use native block. That block is never published,
registered, looked up by PC, or chained. A mapping-state writer, unsupported/faulting opcode,
control-flow boundary, or page edge ends the block before any successor fetch that could
observe the new state. `[GUEST-IJIT]` records the exact compile outcome, instruction count,
end PC, and stop cause immediately before native entry.

The always-on `[GUEST-IJIT] FATAL scalar realm` line includes the current `msr`
and saved exception registers `srr0`/`srr1`, read from the active CPU state only
on the fatal arm before the unchanged abort. `msr & 0x10` is DR; `msr & 0x20`
is IR. These values distinguish the access mode in [#2337](https://github.com/khawkins98/NewSheep/issues/2337)
without inferring it from the EA. The saved registers alone do not identify an
earlier writer, prove a nested DSI, or establish which routing change caused it.

The same fatal arm always adds `FATAL-STATE` and 32 `FATAL-GPR` rows, including
when shutdown history is OFF. They identify the passed `RSTATE` register-image
address, compiled PPC opcode, raw stored `state_pc`, LR/CTR and the low 32 bits
of each GPR. `state_pc` is not substituted for the emitted fault PC; a native
block can leave that slot at another boundary. The opcode is the compiled
word, not a second fault-time instruction fetch. No guest memory, MMU reader
or last-observed CPU supplies these fields, and a null image reports
`UNAVAILABLE` rather than fabricated registers. Successful classifier arms
branch past this work. This allows a fatal image without enabling the history
recorder's earlier counter work; it does not establish timing neutrality,
input ownership, exception causality or a repair.

### CPU-owned register and Tick snapshots for issue 2337

Exact literal `NS_M18_2337_CPU_SNAPSHOT=1` enables RPC method 44, a no-argument
string response, independently of the legacy Inspector register dump. Default
OFF returns `DISABLED` and emits no snapshot wake test in native blocks.
A request raises a **host CPU special flag**, not a guest interrupt. The CPU
copies its own PC, MSR, SRRs, DAR/DSISR, LR/CTR, 32 GPRs, CPU identity and execute
depth before servicing other flags at `check_spcflags`. Native block-entry polls
return for this flag even when the phase profiler is disabled. Requests can
change scheduling; this is not a timing-neutral observer.

`CAPTURED` means one CPU-owned special-flag boundary answered that request ID.
PC names the next architectural boundary, not a sampled native instruction.
There is no debugger attach, guest trap, guest-state write or live-register
fallback. Each request expires after 250 ms; absent CPU service, busy mailbox,
clock failure or unavailable CPU reports `UNAVAILABLE`. A timed-out writer
cannot answer a later request. An unserviced intra-block loop remains unmeasured;
request timeout does not establish idle, deadlock or stopped guest time.

The response carries two checked four-byte host copies of each named Ticks
view (`NATMEM_OFFSET+0x16a`, emulator arena base `+0x16a`). Read status and
within-pair consistency are explicit. A failed read's numeric field is not a
measured zero. These are **raw views**, not authenticated current MMU serving or
an atomic snapshot of concurrent host timer writes. Record successive request
IDs/timestamps, CPU identity, depth, read status and view consistency before
describing observed advancement; even agreeing views do not authenticate which
guest task or translation owns the bytes. Interpreter/legacy boundaries use
the same flag handler; code which never services the flag remains unmeasured.

Use an exact live lease guard and the intended run's PID-bound RPC endpoint,
checked on both sides of every request. Extracted production adapter/mailbox and
native wake encoding controls live in `SheepShaver/tools/tests/test_cpu_state_snapshot.py`.
Live reachability is VERIFIED on ROM 9.0.1 / NK v02.27 x guest-authored VM on x
a fresh private canonical Photoshop 9.2.2 clone: the Finder control at
`b4fc81f13` returned three successive request IDs from the same CPU, depth 1,
with changing PCs and advancing, internally consistent raw Tick pairs. Evidence:
`/Users/Shared/macemu/dumps/i2337-cpu-snapshot-control-B-20261004/`.
That control used diagnostic cleanup; it did not run Photoshop, Quit or authentic
Shut Down. Post-Quit service remains UNMEASURED, and this observer supplies no
causal repair for [#2337](https://github.com/khawkins98/NewSheep/issues/2337).

### Shutdown register history for issue 2337

Exact literal `NS_M18_2337_SHUTDOWN_HISTORY=1` enables a default-off,
register-only history. It starts retaining rows when the existing host-shutdown
phase reaches 2, immediately before authentic ADB Power-down input. This phase
marks the host request, not guest acceptance. Earlier hook calls contribute only
to `before_shutdown`; they cannot fill the ring. No guest memory is read or written.
When armed, those earlier calls still increment a counter under the host mutex.
Phase exclusion limits retained data, not observer cost before shutdown.

`[2337-HISTORY]` retains the last 256 chronological rows and counts all observed
events without the NK-window printer's eight-hit cap. `MSR-STORE` records the
architectural setter after its store (`aux0` is the previous MSR; `op=0` because
the setter has no opcode). `SRR0-STORE` and `SRR1-STORE` record interpreted `mtspr`
stores. `RFI-COMMIT` records the committed return PC/MSR (`source` is the RFI PC,
`aux0` its old MSR). `DSI-COMMIT` records canonical scalar and composite delivery
after the handler PC is published (`aux0` DAR, `aux1` DSISR, `aux2` handler PC).
`WINDOW-OUTCOME` records canonical scalar transactions wholly within
`[0x00eff000,0x01000000)` before destination-register publication: `aux0` EA,
`aux1` the `GuestDsiLiveOutcomeStatus` enum, `aux2` the authenticated candidate's
resolved PA on completion, or `ffffffff` when unavailable. A prepared fault is
followed by its delivery row; a completed transaction is not yet retirement.

The exit callback dumps the retained history. A host mutex protects recording
and dumping, including a timeout drain running outside the CPU thread; it adds
diagnostic work and can briefly pause recording while output is written.
The emitted scalar-fatal
arm dumps it before the unchanged abort and adds the compiled opcode, EA and all
32 GPRs from the actual flushed `RSTATE` image. Each row prints its register-image
pointer as `cpu`, so a different CPU's prior row cannot silently stand in for the
faulting state. `coverage=UNREACHED`, per-event counts and `overwritten` identify
missing or truncated coverage. Native fatal fixtures verify the actual AArch64
argument seam with the observer both enabled and disabled; a host fixture checks
strict gating, phase exclusion, wrap order and differing CPU identities.

This observer does not cover raw MSR/SRR copies outside these hooks, every
exception class, BAT/direct transactions, or composite window completions.
It does not authenticate a saved context's producer or guest task ownership:
`writer_ownership=UNMEASURED` remains explicit. It is a diagnostic arm with added
register-copy work, not timing evidence. Nonrecurrence does not establish a repair.

`[HOST-EXEC-SEAL]` ([#1366](https://github.com/khawkins98/NewSheep/issues/1366), always on, one line per outcome) is the receipt for the two
emulator-owned instruction ranges that [#1366](https://github.com/khawkins98/NewSheep/issues/1366) declared: the ROM patch/mirror band
`[0x50400000,0x50500000)` and SheepMem `[0x50510000,0x50590000)`. Before either is read directly,
the guest's own walk runs at that EA and must AGREE -- `TRANSLATION_MISS` (it has no mapping) or a
resolution with `pa == ea`. `honoured ea=... walk=... pa=...` names which of the five walk statuses
the fetch actually got; `DECLINED` means the guest really does map that EA, the seal stood down,
and the architectural ISI route answered instead. **A non-zero `DECLINED` count is a finding.**
`[HOST-EXEC-WINDOW] NOT DECLARED` at startup means `SheepMem::Init()` could not prove that
`ROMBaseHost`-relative addressing reaches the region, so neither range is declared and VM-on
fetches into them keep taking an architectural ISI.

`[NATIVE-OP-CENSUS]` ([#1366](https://github.com/khawkins98/NewSheep/issues/1366), always on, one line at exit) counts entries to `execute_native_op()`
per selector -- the far END of the SheepMem callback thunks, not the fault path. It is the in-band
positive control for the above: `faults == 0 && video_doio == 0` is a different failure, not a
pass. Unlike `[GUEST-IJIT]`, it is installed on VM-off arms too, so the same instrument measures
both arms ([#1363](https://github.com/khawkins98/NewSheep/issues/1363)'s non-measurement trap).

`NS_GUEST_IJIT_BEGIN_TRACE=1` is an opt-in fatal-only receipt for this lane. It names the
authority predicate that rejected entry (and sealed ISI outcome/reject enums when applicable);
it never retries through a different reader or changes the mandatory fail-closed result.
For a bounded success capture, `NS_GUEST_INSTRUCTION_A64_TRACE_PCS` accepts up to 32 exact,
semicolon-separated PCs and emits only the first sealed success whose instruction span covers each
requested PC; it has no effect on execution. Coverage is intentionally by the final sealed span,
not just its entry, so a selected compare/branch interior cannot become a false negative.

`NS_M18_VM_POSTPUBLISH_SCHEDULER_RECEIPT=1` is a separate default-off [#1148](https://github.com/khawkins98/NewSheep/issues/1148) observer. Only after
the authenticated post-publication receipt is live, it records at most 16 exact MakeUnready and 16
exact MakeReady transitions at `00f23e4c`/`00f23ed8`, independently capped so a hot unready loop
cannot hide a ready. It reads the target TCB and KDP operands through canonical translation and
labels failed reads rather than manufacturing a task or timer value. The QEMU trajectory plugin's
`callsite_prev_tb=1` is its oracle counterpart for an LR-zero tail entry: it reports the immediately
preceding translated-block leader after `pcs_after`, explicitly not an invented branch-PC caller.
Both facilities are read-only evidence; neither alters guest queues, task state, tick, or readiness.

An interior candidate fault is not delivered speculatively and its PTE R bit is not changed.
If at least one safe instruction precedes it, the authenticated prefix returns unchained with
PC set to that candidate; a fresh current-PC transaction then performs the architectural R
update, if required, and prepares precise ISI. The process lane pins this order with a two-op
prefix at `0x10012ff8`, a protected R=0 PTE at `0x10013000`, ordered
`AuthenticatedPrefix`/`ArchitecturalFaultAtEntry` receipts, committed prefix registers, an
untouched poison register, and the final precise ISI state. The live-session unit test, not
the final PTE value by itself, proves the speculative probe made zero CAS calls.

The exact production v02.27 runtime has one success-only bootstrap case: when the actual
CPU snapshot has `MSR[IR]=0`, the wrapper may complete before NanoKernel exception tables
exist, but only if the live transaction returns an authenticated `RealModeIdentity` witness
with Effective address = physical address = current PC. The lexical opcode-test lease cannot
authorize this path. An IR-off fault, non-memory endpoint, malformed witness, or state drift
is fatal with no ISI plan. With `MSR[IR]=1`, the complete writable-EWA/vector/handler-prefix
preflight still occurs before the transaction, because a Protection or Guarded PTE fault can
set R before reporting ISI.

A rejected, fatal, malformed, or post-transaction-fatal outcome stops loudly. There is no
retry through `vm_read_memory_4`, no same-number flat fallback, and no caller-supplied
fault/vector/witness seam. PTE-backed fetches retain the canonical R-update rules, including
R-before-ISI for matching-PTE Protection and Guarded faults. The process-isolated opcode
lane may use its own translation-unit-private lexical v02.27 scope; it has no setter and is
unreachable from a normal boot.

Gate-off is the control: it retains the existing decode-cache, uncached-interpreter, and JIT
selection and does not call the canonical facade. Primary gate-on with the A64 gate off is
still the [#1070](https://github.com/khawkins98/NewSheep/issues/1070) one-step interpreter reference. Both gates on select only the uncached,
immediate-use AArch64 correctness lane above; this is not reusable JIT instruction-MMU cache
support. Neither route covers 68k `Dr68kFetch`, establishes a reusable translation epoch,
proves boot progress, or claims that Sacrifice launches. Those remain later [#1036](https://github.com/khawkins98/NewSheep/issues/1036) and
product-acceptance work.

The current HEAVY real-ROM gate-on control is intentionally fail-closed rather than a boot
claim. SheepStation reaches the exact entry `0x0020f078` with its legacy cold MSR `0x0000f072`
(`IR=1`) but without the Open Firmware translation state or a published live ISI table, so
the first canonical fetch rejects before reading an opcode. The matched QEMU v02.27 oracle
was measured at the same entry with MSR `0x00002030` and a working firmware mapping. This
locates a missing launch-state producer; neither address nor the oracle value is authority,
and this checkpoint does not forge either mapping or exception route. The full halted-vCPU
translation state behind that MSR value (SDR1, all-zero IBAT/DBAT, the resolving hash PTE, and
the still-unmapped `0x400` ISI vector) is banked as a reproducible, schema-tested capture in
[`SheepShaver/tools/oracle-corpus/qemu-chrp-entry-901.json`](../tools/oracle-corpus/qemu-chrp-entry-901.json).
On the SheepStation side, gate-on canonical fetch at this same entry fails preflight with the exact
enum `[GUEST-ISI] canonical fetch failed pc=0020f078 outcome=1 reject=4 ...` (`PreflightRejected`/
`RouteInvalid`: the check expects the later NanoKernel KDP/SPRG/SDR1 exception-realm contract,
which does not exist yet at the client's first instruction); the AArch64 lane surfaces the same
rejection as `[GUEST-IJIT] FATAL begin pc=0020f078 status=3` (`Rejected`). Recovery is tracked by
[#1078](https://github.com/khawkins98/NewSheep/issues/1078).

### Corruption-first playbook (the [#101](https://github.com/khawkins98/NewSheep/issues/101) lesson, generalized)

The [#101](https://github.com/khawkins98/NewSheep/issues/101) CFM bug looked for weeks like a "missing producer" — until someone looked
at the raw guest bytes and noticed the `'pwpc'` architecture tag had been
byte-reversed to `'cpwp'` by a JIT `vperm` bug. **Before re-opening a "producer never
ran" theory on a persistent "X never happens" wall, rule out corruption of X's
inputs first** — it's cheaper than a new RE theory and it's exactly the mistake that
cost weeks last time. Sequence:

1. `NS_M18_PAGED_READ=0xADDR[:len]` (or an `NS_PROBE_PC` `[rN:SIZE]` dump) — read the
   live bytes X actually consumes.
2. `python3 SheepShaver/tools/diagnostics/ss-corruption-scan.py --in DUMP --base 0xADDR` — flag
   any byte-reversed tag/pointer/run (offline, read-only; exits non-zero on a HIGH-confidence
   hit). See `SheepShaver/tools/README-corruption-scan.md`.
3. If flagged: confirm against an oracle (a `qemu-mondump.py` read of the same region on the
   QEMU rig: did the real boot's bytes differ, or is this an emulator-only artifact?).
4. `NS_JIT_WATCH_ADDR=<addr, hex no 0x>` (needs `NS_JIT_TRACE_RING=1`) — catch the writer PC
   that produces the corrupted value.
5. `NS_JIT_INTERP_RANGE=LO-HI` (forces the writer's block to run interpreted so a
   step/decode tracer can see it) — prove the JIT codegen path (not the interpreter) is
   the cause before touching `ppc-jit.cpp`.

### Exit-RAM lazy-switch signatures (`ss-ram-corruption-scan.py`, [#2051](https://github.com/khawkins98/NewSheep/issues/2051)/[#2053](https://github.com/khawkins98/NewSheep/issues/2053)/[#2056](https://github.com/khawkins98/NewSheep/issues/2056))

`ss-corruption-scan.py` above reads words you already dumped. `ss-ram-corruption-scan.py` reads
a whole retained `ram-at-exit.bin` (or `.gz`; file offset = guest physical address) and looks for
the two damage shapes the NanoKernel's lazy FPR/VR switch leaves inside ROM BlockMove. It boots
nothing and never writes the dump. It needs numpy.

| Subcommand | Finds | Default exclusions |
|---|---|---|
| `splat DUMP...` | Runs (at least 5) of 16-byte-aligned rows where at least 12 lanes hold one byte: a vector-register splat image. Each run is fitted to an intact source in the same dump as `vperm` of two 16-aligned source quads with one fixed permute control. `lane_function_2051` marks the [#2051](https://github.com/khawkins98/NewSheep/issues/2051) shape `{src[S] x14, src[S+17], src[S+12]}`; `signature` groups the other lane functions. | Runs whose best source is itself splat-like are `REPETITIVE`, not `FIT` |
| `fp8 DUMP...` | Isolated `{x, 0, D}` units, where D is an integer TimeBase-shaped double below a Ticks-derived bound, classified by owning SysZone block: `IN-DATA`, `HANDLE-HEAD`, `NESTED-HANDLE-HEAD` (a duplicate image), `BLOCK-TAIL`, `FREE`, `NOBLOCK` | `STACK` (a compiled FP routine's own frame, which is legitimate); `D%1024==0`; `x` that looks like a double. With 3 or more dumps, values or addresses that recur in 3 or more dumps |
| `heap DUMP...` | Strict SysZone walk (`next.prev == this`), relHandle-to-master-pointer mismatches, dangling master pointers, free-list consistency, and whether FP8, TB@+8 or splat units sit on a header or master-pointer block. `--stacks` adds the back-chain stack census | The zone trailer and the `0x100120` VM-shadow seam block are marked `baseline` |
| `lanefit DUMP --dst A --len N --src B [--src-dump D2]` | Per-lane source offsets for a region you already located | - |
| `extent DUMP --controls C... --start A --len N` | The first and last byte where the victim differs from bytes all controls agree on, with both ends mod 16 | - |

```bash
T=SheepShaver/tools/diagnostics/ss-ram-corruption-scan.py
python3 $T splat RUN/ram-at-exit.bin            # ~20-45 s per 256 MiB dump
python3 $T fp8 A/ram-at-exit.bin.gz B/... C/...  # >= 3 dumps turns on the recurrence filter
python3 $T heap --stacks RUN/ram-at-exit.bin
```

Exit codes: `0` means scanned; `1` only with `--fail-on-hit`; `2` means **UNMEASURED** (no
numpy, an unreadable dump, or no plausible SysZone). `--json` writes one document to stdout.

**Calibration (VERIFIED on retained VM-on 9.2.x dumps, 2026-09-26):**
- **Soff1** (`i1608-arm2-vmon-20260924/i1608a2-Soff1`), `splat` at defaults: 3 runs are `FIT`.
  - Two are the [#2051](https://github.com/khawkins98/NewSheep/issues/2051) regions, both `lane_function_2051`: AINI `007af060` (20 rows) and the
    halfword table `0890a700` (27 rows).
  - The third, `08789720`, is an alpha-mask bitmap. It is a **false positive**, so read the
    bytes of any `FIT` that is not `lane_function_2051`.
- **R3** (`i1959-lmwo-20260924/R3`): the [#2044](https://github.com/khawkins98/NewSheep/issues/2044) variant-B colour table at `00950d00` is `FIT`
  (21 rows). The retired `{X x14,Y,Z}` filter (`--shape 2051`) does not find it at all.
- **rQ3-be** (`i1937-bisect-20260925`), `fp8`: finds `00a3d500` and `00a3d520` as `IN-DATA`.
- **Gate A/B** (`i2051-gate-ab`), `fp8`: r3-VF and r7-VF have 0 victims and 1 excluded `STACK`
  hit each, matching [#2053](https://github.com/khawkins98/NewSheep/issues/2053).
- **Q1b** (`i1760-census-20260923`), `heap`: the one non-baseline break is at `0095c8b0` with
  `TB@+8`, matching [#2056](https://github.com/khawkins98/NewSheep/issues/2056).

**What a hit does not show:**
- Exit RAM cannot see damage that was rewritten before exit.
- A run whose source is gone is `UNFIT`, so splat counts are a floor.
- `fp8` has no control diff. A unique legitimate TimeBase field outside a stack block still
  counts.
- `vm_guess` comes from `$B78`, which agreed with the profile in 107 of 112 [#2053](https://github.com/khawkins98/NewSheep/issues/2053) dumps. It is
  SUSPECTED, not the arm of record.

The [#2051](https://github.com/khawkins98/NewSheep/issues/2051)/[#2053](https://github.com/khawkins98/NewSheep/issues/2053) harness regressions (verbatim BlockMove plus NK lazy-save injection) are in
PR [#2052](https://github.com/khawkins98/NewSheep/issues/2052) as `jit-test/run-vec-gate-lazy-switch.py` and `run-fp-gate-lazy-switch.py`, not here.
The QEMU oracle plugin used for that measurement was retired in [#3646](https://github.com/khawkins98/NewSheep/issues/3646); git history keeps it.

## Which tool for which question

Pick the tool by the question you are actually asking. Several of these are
**under-used** — reach for them before hand-rolling RE. Addresses these tools
read are indexed in
[`docs/newworld-boot/ADDRESS-CODEX.md`](../../docs/newworld-boot/ADDRESS-CODEX.md);
the probes symbolize against it.

> **★ This table is the canonical tooling matrix** (`docs/dev/AGENT-CONTEXT.md` §Instruments
> points here — keep ONE matrix, not copies). The **Blindspot** column is load-bearing:
> it is *what each tool can mislead you about* — the recurring failure mode is reading a tool's output as
> something it does not measure (construct validity). **Keep this matrix current when you add a tool.**
> How the tools fit together → the **verification workflow** right below the table.

In commands below, replace `<profile>` with the profile for the ROM/media under test
(`heavy-baseline` is the generic v02.27 control). A profile-less slot launch is invalid.

**Clock ownership versus rate ([#1869](https://github.com/khawkins98/NewSheep/issues/1869)).** After acquisition, valid samples with
positive guest `Ticks` residual (total change minus named host contributions)
renew guest ownership even when cadence is outside the acquisition band. A slow
but live writer must not acquire a concurrent full-rate host writer. Two valid
zero-residual intervals still restore host fallback; invalid sampling windows
break that sequence. This does **not** qualify the clock rate: e2e rate and
stability limits remain unchanged. `NS_GUEST_CLOCK_RENEW_LIVE=0` selects the old
cadence-based renewal for same-binary controls; all other values use live-writer
renewal. `[GUEST-CLOCK] renewal_policy=live-writer|legacy-cadence` identifies the
selected policy when the handoff sampler runs. The authentic ROM producer hook
is a one-shot reach latch at translated-block boundaries, **not** a count of
every guest tick instruction or evidence of current execution by itself.

| Question | Tool | Invocation (minimal) | Blindspot — what it can MISLEAD you about |
|---|---|---|---|
| **Did a default-on selector resolve to the intended A/B arm?** | `CONFIG-FP resolved=...` | Read the single boot fingerprint; compare the named selector as `=0` vs `=1` before comparing trajectories. Policy table: `docs/newworld-boot/GRADUATED-SELECTORS.md`. | The legacy `gates=` field reports selected raw inputs, not profile-aware policy. Removing a variable is not an off arm on NewWorld. A resolved value proves configuration, not that the guest reached or consumed the behavior; retain a liveness control. |
| **Which 3D route did the run select?** | `CONFIG-FP host3d=<requested>/<platform>/<resolved>` and `[ATI-HOST-3D]` | Compare the fingerprint in `last_run.log` or the SheepStation bug report's `graphics-route.txt`; use `[ATI-PRIM-SINK] host={...}` completion counters for liveness. | `inactive/none/cpu` means the authentic Rage128Ps execution path was not configured. Route selection alone does not prove that a guest submitted a supported draw. |
| **Did host-3D work cross Restart or shutdown?** | `[ATI-HOST-3D] FATAL: pending host work crossed ...` | Treat either line as a renderer ownership failure; preserve the complete log and reproduce with the same `CONFIG-FP` route. | Normal absence is not proof that Restart occurred. The production boundary retires the owned queue first and aborts only if platform work nevertheless remains pending. |
| **Is the binary I'm about to boot built from the CURRENT sources?** (pre-flight — run FIRST) | `tools/check-build-fresh.sh` | `SheepShaver/tools/core/check-build-fresh.sh` (`--fix` rebuilds) | **None by design** (mtime, lie-proof). *Skipping* it is the foot-gun: a stale binary makes wrong results read as a *logic* bug (`stale_build_struct_offsets`). NOT `make -q` — this Makefile false-STALEs a fresh binary (verified 2026-06-20). |
| **Can a long guest-owned wait be shortened for iteration?** | config `timescale 1..16`, overridden by `NS_TIME_SCALE` (default `1`) | persist `timescale 4` in the SheepShaver config, or run `NS_TIME_SCALE=4 SheepShaver/tools/ss-slot-boot.sh --profile PROFILE` | **Never truth evidence.** Values above 1 intentionally change guest-observable time across TB/DEC, VIA/OHCI, scheduled devices, HLE Time Manager/`_Microseconds`, Mac `Ticks`/wall time, and Cuda RTC. They do not multiply host input/IRQ or slot-VBL work. The slot wrapper defaults to scale 1 and `CONFIG-FP` records it. |
| **Is low-memory `Ticks` faithful and which writer owns it?** | `NS_GUEST_CLOCK_TRACE=1` paired clock telemetry | `tools/sheep boot --profile newworld-e2e --timeout 40 --env NS_GUEST_CLOCK_TRACE=1` | Prints one `[GUEST-CLOCK]` sample per 60 host ticks with exact host monotonic time, Ticks, DEC expiries, Unix/MODE_68K/authentic-ROM counters, and owner. A timescale-1 >=10 s interval plus stable one-second samples is rate evidence; endpoint Ticks alone is not. NewWorld JIT production automatically hands off only after two paired intervals prove the signature-derived ROM producer. The authentic-instruction census lives at JIT dispatch seams: interpreter-only runs deliberately fail closed and retain the early host fallbacks. Without any flag, the latch prints one `[GUEST-CLOCK] producer-reached r24= bpc= c_dispatches= jit_s= route_bit=` line when it fires ([#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4 3a): C dispatches completed before it and JIT seconds, i.e. WHEN the producer was first reached, not the OWNER claim, which follows two sampler intervals later; `route_bit=released` means generated code stopped falling back to C for it. If the latch has not fired, `[GUEST-CLOCK] WARN latch-unfired when=ready|exit|route-abandoned producer_r24= c_dispatches= probe_miss_mask= route_bit=held|abandoned|clear bound=` says so once when the route bit is given up after `bound` C dispatches, at exit (normal exit only; registered at the first 4096-dispatch check), and at READY only with `NS_READY_CPU=1` (it rides `[READY-WORK]`). The latch stays armed for C dispatches; the host writers keep owning Ticks until it fires. A latch that fires after the bit was given up prints `route_bit=abandoned-earlier`. It is a receipt, not a verdict. `NS_NW_TICK_HANDOFF=0` is recovery/A-B only and deliberately retains the old duplicate writers. |
| **Which portable low-memory landmarks changed, and in what order?** | `NS_M18_BOOT_LADDER=1` SheepStation boot ladder | Add `--env NS_M18_BOOT_LADDER=1` to a NewWorld paged-MMU profile. | Default-off, read-only twin of `qemu-boot-ladder.py`. At most once per second, through a shared guard reached by the legacy JIT, interpreter, and sealed postpublication instruction-JIT lanes, it samples the authentic private HEAVY/68k low-memory view: `Ticks` `$16a` (long), `BootDrive` `$210` (word), `DefVCBPtr` `$352` (long), vector `$64`, VBL `$6e4`, and sanitized Pascal `CurApName` `$910`. `[BOOT-LADDER]` emits the baseline and non-`Ticks` landmark changes, carrying current Ticks as liveness; this avoids spending its 256-row lifetime cap on clock-only samples while it continues to retain final state. `SUMMARY` reports elapsed liveness, sample/change/emitted/suppressed/unreadable counts and final values. Multiple fields first seen in one sample are `order=tied`: their intra-sample order is INCONCLUSIVE; the first row is explicitly `order=baseline`. Aligned backing words are read once per field/range, but the multiword snapshot is not atomic and no sub-second ordering is claimed. The unaligned longs are assembled bytewise across aligned words. Sheep's `BootDrive` is the exact word; compare it only with the high 16 bits of QEMU ladder's raw long at `$210`. Use the ladder for sequence/landmark comparison, not wall-clock causality, address equivalence, or ownership. A zero is measured only when `readable=yes`; missing private-view samples yield `view=INCONCLUSIVE`. |
| **Did a task use SheepShaver's HLE Time Manager, and where did delivery stop?** | `NS_M18_TM_TRACE=1` | Add it to the otherwise unchanged boot and terminate cleanly. | Read-only `[TM-TRACE]` records the first 32 HLE events per class and prints a summary of `instime`, `prime`, host `expiry`, guest-side `interrupt`, and callback dispatch counts plus the final pending interrupt word. `expiry>0`, `interrupt=0`, and `pending&0x20` distinguishes a delivered-to-host but unconsumed `INTFLAG_TIMER` from a task that was never primed. All-zero HLE counts do **not** prove the guest has no timer: a native `TimeManagerLib` may own the traps, as v02.13 does. It does not inject an interrupt, execute a callback, or modify scheduling. |
| **Did the exact v02.13 direct SWI mailbox cross the split EDP?** | No extra flag; requires the already explicit `NS_M18_V0213_EXPERIMENTAL=1` research launch. Pair with `NS_GUEST_CLOCK_TRACE=1`. | Look for bounded `[SWI-MAILBOX] v02.13 direct live->forge` SetEvent/retirement records, then the clock owner's transition. | The exact admitted family copies only live `EDP+0x1d0` at arena-return boundaries. Alternating nonzero/zero records are guest NanoKernel publication and retirement, not host-created timer pulses. `[GUEST-CLOCK] OWNER=guest` plus advancing `$16a` verifies the downstream native Time Manager cadence. Absence of the records on another family is expected; do not add a family override or write `$16a`. |
| What did the 68k execute / how did it reach here? | `NS_DR_R24_RING=1` (68k PC ring) | `NS_DR_R24_RING=1 NS_TERM_DUMP=1 SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label r --timeout 30` | **under-used — prefer it** for "what path led here". 68k PCs ONLY (blind to PPC/NK). "r24 advanced/unchanged" is a *downstream proxy* — for the NK's actual decision use DECODE_TRACE, not the ring. |
| **At which ROM branch and guest-Tick state did the QEMU oracle reach a bounded set of 68k PCs?** | `qemu-r24-plugin.c` with `NS_R24_REACH` | `NS_R24_REACH=0xffc03610:0xffc03968 QEMU_EXTRA_ARGS="-plugin /tmp/qemu-r24-plugin.so -d plugin" tools/qemu-rig.sh --rundir /tmp/qr --timeout 60 --quit` | Read-only, default-off, maximum 16 exact QEMU-native raw-r24 targets. It counts distinct r24 entries only inside the fixed genuine-DR PPC window `[0x68060000,0x68070000)` and snapshots first/last `Ticks`, `BootDrive`, `DrvQHdr.qHead`, and `DefVCBPtr`. It proves branch order and bounded state, not causal ownership, wall time, or comparable hit counts. A MISS is evidence only with the ARMED row, `SUMMARY errors=0`, positive DR callbacks, and the run's required reached targets/lifecycle controls. QEMU and SheepStation media topology differs; compare same-ROM addresses after the documented `0xafc00000` rebase and compare only SheepStation `[0x210]`'s high 16 bits with QEMU's BootDrive word. Before trusting a zero from this or any QEMU r24 plugin, read the archived [four silent-failure traps](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09/DIAGNOSTICS-pre-w22.md#-the-four-silent-failure-traps-every-one-of-them-returns-an-empty-ring-not-an-error) — every one of them returns an EMPTY ring, not an error (ring wraps; dumps only on graceful `quit`; `dispatch=` forces pinned mode; the monitor socket path must be < 104 bytes). That last trap is now ENFORCED rather than merely documented: `qemu-rig.sh` binds a probe socket inside `--rundir` before launching QEMU and refuses with the measured length and the limit, instead of running to completion with `(monitor not ready at Ns)` at every stage and zero frames. |
| **What do the QEMU oracle guest's organic Virtual Memory/File Mapping Gestalt calls report after startup?** | `qemu-gestalt-observer-plugin.c` | Build with the source-header recipe, then `NS_QEMU_GESTALT_OBSERVER=1 QEMU_EXTRA_ARGS="-plugin /tmp/qemu-gestalt-observer-plugin.so -d plugin" tools/qemu-rig.sh --rundir /tmp/qg --timeout 90 --quit` | Default-inert and read-only. It observes authentic guest `$A1AD` instructions in the Apple DR arena and pairs D0/A0 at the exact continuation, capped at two samples per `'flmp'`/`'vm  '`. It does not call Gestalt, turn VM on, or infer capability from the Memory UI. `PASS` requires both selectors to be queried twice and stable; a selector the workload never calls remains explicitly INCONCLUSIVE. The separate `NS_QEMU_PTCH420_VM_OBSERVER=1` mode also owns one exact provider FE06 wrapper and follows the selector-0 NanoKernel bridge through `f18640→f18c28→f18c2c→f187bc→f187c0→f187c8→f18800`, then requires admitted R10 `6806da60`, exact word `2c03ffff`, and R3 zero. This is an ordered retirement/result receipt only: `f18c30` is not a BLR, and no SP/LR/NV/CR/FPR/VMX ABI preservation is claimed. Pair with two agreeing Finder-era MMU-on reads and advancing `Ticks`; plugin register reads can substantially slow a diagnostic boot. |
| **Did QEMU complete the same dynamic C5 ptch420 VM receipt?** | `qemu-gestalt-observer-plugin.c` + `NS_QEMU_PTCH420_VM_OBSERVER=1` | Build with the source-header recipe, then set that variable to `1` with the existing plugin invocation. | Default-inert/read-only and exact-only. It authenticates C5 grammar plus Pascal stack, reads the live `$2a6` SysZone and requires the relocatable Handle backlink relative to it, then requires the bounded extent/hash, `jsr(a0)`, saved exact return word, payload return, and first organic `Gestalt('vm  ')`. The PPC stack delta at this nested QEMU callback may be `UNAVAILABLE`, never silently treated as a guest mismatch. It records first 256 and last 32 payload-relative prefetch offsets with repeat counts. QEMU run-local heap addresses are never emitted or compared; an unpinned rig ROM remains structural evidence only. |
| **What scheduler context did the successful QEMU selector-0 transaction actually select and resume?** | `qemu-gestalt-observer-plugin.c` + `NS_QEMU_FINAL_SELECTION_RECEIPT=1` | Use the same snapshot-backed `QEMU_DISK_IMAGE` plugin command; the gate automatically enables its selector-0 ownership prerequisite. | Default-off/read-only, exactly one owned transaction. It binds after the exact selector-0 native entry authenticates a generation but before saved-R10 retirement. It inventories the QEMU ROM aperture in 4 KiB pages using current-vCPU translation as mapping authority: every page is translated before/after reading, and adjacent virtual pages require adjacent physical backing with checked overflow. Leading/trailing unmapped pages are allowed, but short reads, unstable/noncontiguous translation, internal holes, multiple runs, or under-floor coverage are `UNAVAILABLE`. A failed vaddr read never defines a hole and its output length is ignored. On the first such failure only, `ROM-READ-FAILURE-PROBE` reports the retained VA/physical endpoints, one-byte virtual result, and exact one-byte/4 KiB hardware-read enums and lengths; its bytes are never admitted, and it does not change the 2 MiB floor or any acceptance rule. Unique raw seven-word entry content must equal the owned live entry before deriving the copied-NK delta; raw PCs never substitute for execution PCs. The full live decision quartet and every path/CB/SPR/RFI boundary word are reauthenticated. It records R30/R31 and actual branch, verifies TCB→CB, pairs raw `mtsrr0/mtsrr1` with SRR0/SRR1, and requires real `rfi`→captured-SRR0 plus a resume hash. The per-instruction callback and one-time inventory may perturb lifecycle/timing: require an exact-medium plugin-off lifecycle control and two agreeing snapshot-on treatments with one frozen plugin/disk identity before causal use. Compare semantic fields only. |
| What were ATADisk's allocation/final-read/driver-handoff values at stable late anchors? | `NS_DR_R24_ALLOC_SNAPSHOT=1` + `NS_DR_R24_STREAM=/path` + nonzero `NS_DR_R24_START_PC` | add to a late-armed `NS_DR_R24_STREAM` boot | Default-OFF, bounded and atexit-only. Fixed 9.0.1 addresses: use only on the matching ROM path. The three views expose host backing/classification; they do not forge guest state or prove full NK translation semantics. |
| What 68k block jumped INTO wild/zero RAM? (clean→wild transition) | `NS_M18_WILDTRAP=1` (NewWorld-gated, default-off) | `NS_M18_WILDTRAP=1 SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label w --timeout 40` | One-shot: latches the **FIRST** time the 68k PC (gpr[24]) enters the wild RAM window `[0x10000000,0x10100000)` and dumps the preceding 64-block raw trail (newest non-wild = the block whose tail `jsr`/`rts` went wild = the corruption site) + live a7 candidates (gpr[1]/gpr[23]) + stack windows. Solves the gap where `NS_DR_R24_RING` only dumps the TERMINAL loop at exit, not the first entry. Disasm the newest non-wild trail PC to name the wild-dispatch instruction. |
| srr0 at the trap during a MixedMode/excursion (settle i-vs-D) | `NS_M18_TRACE_SRR0=1` (NewWorld-gated, default-off) | `NS_M18_TRACE_SRR0=1 SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label s --timeout 40` | Latches any twi/tw trap (in the execute_illegal arm, BEFORE NK-dispatch) firing while the 68k PC (gpr 24) is in a wall region [0x10060000,0x10070000): logs srr0(pc)/lr/opcode/slot/r24/r3. Catches KCall traps the glue [EXC] PROGRAM log misses (under NK-supervisor the live NK dispatches them invisibly). srr0=0x6806e8c4/slot 1 = KCall#1 RunAlternateContext reached. |
| **Did exact v02.13 reject a deliberate late KCall #1 before its handler?** | `NS_M18_DECODE_TRACE` + `NS_M18_BLUE_ABORT_TRACE=1` | `NS_M18_DECODE_TRACE='0x00f13770:r3,r4,r6,r7,r8,r10,r11,r13;0x00f134e0:r3,r6,r8,r23,r27,r31' NS_M18_BLUE_ABORT_TRACE=1 NS_M18_BLUE_CTX=auto NS_TERM_DUMP=1 SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label kcall-reject --timeout 30` | Exact-v02.13-only recipe. At `0x00f13770`, `r8=4` plus `r10=0x6806e8c4` identifies slot-1 KCall #1 and `r7=0` is the loaded EWA flags at the Program classifier rejection. The historical zero at `0x00f134e0` does not by itself exclude that exit: DECODE_TRACE anchors cannot certify all lanes. It also does not identify who cleared the flags. Pairing the abort observer connects only the rejected exception to the no-debugger fallback. Do not apply these relocated PCs to another ROM family or infer a flag producer from a downstream helper write. |
| **Who last changed exact v02.13 EWA flags before a late KCall rejection?** | `NS_M18_EWA_FLAGS_TRACE=1` | `SheepShaver/tools/sheep boot --profile heavy-ata-aim-addbus-v0213 --env NS_M18_EWA_FLAGS_TRACE=1 --env NS_M18_BLUE_ABORT_TRACE=1 --env NS_M18_BLUE_CTX=auto --env NS_TERM_DUMP=1` | Read-only single-sequence ledger for exact v02.13 `EWA.Flags=0x1fefdff0`. It counts exact EWA/shared-ECB stores, scheduler handoffs, slot-1 classifiers, handlers, rejections, and `kcResetSystem` entries, retaining only 64 interesting rows. The first terminal zero signature is reset entry `0x00f13500` with `r3='Gary'`, `r4=0x05051956`, live `r7=0`, forge KCall base `0x5046e8c0`, `XLM_KERNEL_DATA=live KDP`, live ECB, and direct flags zero; reset return `0x00f1352c` then feeds `IntReturn` store `0x00f12204 ffa80000 -> 0`. [#770](https://github.com/khawkins98/NewSheep/issues/770): static direct prologue `0x5046fb44` is the final r7 writer (`lwz r7,0x660(live KDP)`); generated guest `li r7,0` is not. [#772](https://github.com/khawkins98/NewSheep/issues/772): source opcode FC1E comes from installed System `boot` ID 3's disk-`krnl` replacement helper; the ledger separates its copied PPC code buffer from the original caller A7 saved in A2. [#774](https://github.com/khawkins98/NewSheep/issues/774): v2 leaves KDP `+0x660` unnamed and owns flags at `EWA.Flags=SPRG0-0x10`; the direct veneer is a legacy-interface mismatch, not a missing v2 producer. The later [#764](https://github.com/khawkins98/NewSheep/issues/764) scheduler cycle is separate. It refuses other ROMs and reports retained/dropped counts. A READY run with all slot-1 inputs nonzero, `handlers=slot1`, `rejects=reset_entries=0` is the accepted control. |
| **Did a late `RunAlternateContext` excursion return, and which 68k instruction resumed first?** | `NS_M18_XCUR_TRACE=1` (NewWorld-gated, default-off), optionally `NS_M18_XCUR_TRACE_AFTER=N` | add both to an otherwise unchanged asset-backed slot boot and terminate with `NS_TERM_DUMP=1`; v02.13 late-arm precedent is `N=100000`. | Read-only rolling last-eight ledger plus an eight-identity census at the taken-KCall seam. Each retained slot-1 row pairs to slot 0 and then to the first authentic DR-arena 68k dispatch, recording source PC (`prefetch r24 - 2`), opcode, D0/D1/A0/A1/A7. `fetch_superseded/lost/pending`, `account_ok`, and identity overflow prevent a native-to-native switch, teardown, or unretained target from becoming a false caller claim. **v02.13 ([#922](https://github.com/khawkins98/NewSheep/issues/922)):** exact-tip run `20260812-105624.52482` joined all 3,497,816 completed late returns with zero loss to one identity: FE02 at run-local `0x17dfe160`, D0 `0x2100`. Loaded FE02 addresses vary between runs; the stable identity is the opcode/result and [#752](https://github.com/khawkins98/NewSheep/issues/752)'s independently measured NativeATAMgr subtype-3/private-state loop, not one RAM address. The separate ROM `$3b4` poll is not the immediate retry caller. |
| **Does exact v02.13 NativeATAMgr complete the specific request whose state-1 wait becomes hot?** | `NS_M18_V0213_ATA_REQUEST_TRACE=1` + `NS_JIT_NO_CHAIN=1` | add both to `newworld-e2e-v0213` and terminate with `NS_TERM_DUMP=1` | Read-only, exact-family request census. It captures each heap object dynamically at the wait entry, then conserves completion entry → accept/reject → result-store counts per object. The terminal summary cannot mix earlier successful requests into the blocked one and reports census overflow. Exact-tip run `20260812-112809.71252`: terminal run-local object `0x17dfe444` entered once and stayed state 1 for 521,744 retry reads, with zero completion entries/stores; 16 earlier identities had at least one completion store, census overflow was zero, and aggregate accounting balanced. ATA and PIC independently ended one level event open. This identifies a missing delivery to the terminal request, not the yet-unknown interrupt/driver instruction that should deliver it. |
| What caused a 68k control transfer to a null/low target (null pointer, return-to-zero)? | `NS_M18_NULLTARGET=1` (NewWorld-gated, default-off) | `NS_M18_NULLTARGET=1 SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label n --timeout 40` | Up to 16 captures of r24 high→low transitions: dumps writer PPC block-entry pc + family label (68k jsr/rts vs NATIVE→68k callback) + null_aN (which address reg was zero) + [a7] (stack-top — the `rts`-to-null signal) + full 68k regs + 8-word stack window. Settles the null SOURCE in one shot without a second boot. **#63 finding:** `[a7]=0x00000001` during $FE01 import-resolution (lr=0x500ef258). Reusable for #48 (null A-trap) and any future null-PC fault. See the `NS_M18_NULLTARGET` entry in the capture-only telemetry table below for the full output format. |
| Which sampled raw-r24 range/low-value edges were observed? | `NS_M18_EXC_TRAP=1` (NewWorld-gated, default-off) | `NS_M18_EXC_TRAP=1 SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label e --timeout 40` | Bounded raw samples at existing block-observer sites; **not authenticated SysError/fault/caller evidence**. Later-ROM range `0x50004640..0x50004ab8` includes [#1253](https://github.com/khawkins98/NewSheep/issues/1253)'s known reference-run benign vector-table installer sample `0x50004912`; exact v02.13 uses `0x50007ce0..0x500080b8`. Native excursions may leave stale r24. A-line SysError visibility remains unproven, so absence does not exclude one. Legacy `[EXC-ENTRY SYSERR]`, numbered, CTE and WALK-REAL tags now carry `observation`, `pc_provenance=UNKNOWN fault_origin=UNKNOWN caller=UNKNOWN`; raw previous/current r24 and PPC samples are retained. SYSERR `frame_pc_bits`/`frame_vec_bits` are decoded stack slices with `frame_format=UNKNOWN`, not an authenticated frame. The historical installer example and missed SysError are recorded in [#1253](https://github.com/khawkins98/NewSheep/issues/1253); the proposed A-line bypass explanation remains SUSPECTED. Establish fetched opcode, operands and frame-save path separately; see [source/frame evidence](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1440-SOURCE-FRAME-ROUTE.md) and the [catalogue](DIAGNOSTIC-INDEX.md). Existing caps, filters and guest reads are unchanged; no new coverage witness or no-fault claim. |
| **Which requested PC had a hook observation?** | `NS_M18_DECODE_TRACE='0xPC1;0xPC2'` | `NS_M18_DECODE_TRACE='0x50312b0c;0x503272e0' SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label t --timeout 30` | V2 separates exact pre-handler/leader, containment, ISI attempt and vector successful-fetch observations. Requested/alternate address and observed address are distinct. See the observation contract below; anchors do not certify absence. |
| Register/memory at a block-entry PC? | `NS_PROBE_PC=0xADDR[:fields]` | `NS_PROBE_PC=0x6806e8b0 SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label p --timeout 30` | fires at PPC JIT **block entry**; **BLIND to the arena (`0x6806xxxx`) + relocated-NK (`0x00f1xxxx`) decode-cache** — a silent probe there is the wrong tool, not a measured 0. 68k-PC questions need `NS_PROBE_68K`. |
| Current pointee of a 68k frame's dynamic handle cell? | `NS_PROBE_68K=0xPC[:N]@a6,[[a6+0x28]]` | Add `NS_PROBE_68K_ALLBANDS=1` for System-RAM 68k code; choose the DR's `r24` value (`instruction PC+2`). | `[[aN+OFF]]` or `[[dN+OFF]]` reads the word at the register plus a hexadecimal offset, then reads the word at that resulting RAM address. It prints the cell address and current pointee at the **same dispatch boundary**. It refuses non-RAM addresses and limits the offset to `0x1000`. This is a read-only snapshot, not a writer trace or proof that an earlier call used the same value. |
| Which producer first loses System CDEF16's length? | `NS_M18_2043_CDEF16_PRODUCER=1` | [Resource/PIO/copy contract and live preregistration](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2043-CDEF16-PRODUCER-WITNESS.md). | **Historical:** [#2043](https://github.com/khawkins98/NewSheep/issues/2043) closed 2026-10-01 (UTC), fixed by [#2250](https://github.com/khawkins98/NewSheep/issues/2250), so this row and the other `NS_M18_2043_*` rows below are historical instruments, not scheduled. Default off; mutually exclusive with PIO_ASSOC. Eight target tokens/requests, bounded rows. Joins exact resource/PB identity to first File Manager copy and map-handle binding; actual completed byte routes are separate from checked probes. Metadata disagreement, missing identity and incomplete three-halfword association refuse. Producer exact-tip gate PASS17/17; qualified live coverage UNMEASURED, no crash-fix claim. |
| Why was a CDEF16 candidate refused? | `NS_M18_2043_CDEF16_CANDIDATES=1` with the producer | [Candidate refusal contract](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2043-CDEF16-PRODUCER-WITNESS.md#candidate-refusal-witness-default-off-live-unrun). | Eight reason counters; independent checked views, unchanged admission, first/last per reason and eight target-looking snapshots. Separate 24 detail-row cap; never spends producer rows. Probes are not served authority; live UNRUN. |
| Did System CDEF16 reuse a nonnull zero-size handle instead of reading its length? | `NS_M18_2043_CDEF16_DECISION=1` | [Resource Manager decision witness](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2043-CDEF16-RM-DECISION.md). | Default-off, independent of the length producer. Exact v02.27 native PC/opcodes, checked System map/ref and fresh token/frame pairing. Eight qualified calls, 64 rows. A paired nonnull pointee with checked zero REL and completed bypass binding identifies reuse during that call; probes do not authenticate the served PA or original allocation. Live UNRUN. |
| Which PPC read and store consumed WDEF0's ATA length bytes? | `NS_M18_2043_PIO_ASSOC=1` | Read `[2043-PIO-SOURCE]` and `[2043-PIO-CPU]`; [contract and unrun outcome table](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2043-PIO-PRODUCER-WITNESS.md). | Default-off, eight source tokens and 128 CPU rows. Opcode-bound callbacks cover relocated `lhz r0,0(r30)` and `sth r0,14/16(r31)` in both JITs and interpreter; actual EA and DR0/DR1 are retained. No fixed cache slot. Missing AFTER, lost/capped records, another opcode or an unmatched consumer is NO COVERAGE. No live producer claim from fixture passes. |
| At [#2043](https://github.com/khawkins98/NewSheep/issues/2043)'s late `ffbe` F-line, did the live DR prefetch and handle agree before the exception frame changed the registers? | `NS_M18_2043_CONSUMER_EDGE=1` | Add to the VM-on Photoshop arm with `NS_M18_FLINE_TRACE=1`; read `[2043-CONSUMER]`. | Default-off, one-shot, read-only at the native F-line bridge. It fires only for `ffbe` inside guest `$00900000..$00a00000`, before the 68k exception frame is built, and prints the selected opcode, r27 prefetch, `[$402b0]`, SP, A0-A6 and D0-D3. A match proves fault-time byte/pointer agreement on this arm; it does not name the branch instruction or cover other heap layouts and F-line routes. Armed silence is no matching bridge, not a healthy guest. |
| Did [#2043](https://github.com/khawkins98/NewSheep/issues/2043)'s 68k `jsr (a0)` fetch the flat-view bytes or different VM alias bytes? | `NS_M18_2043_FETCH=1` | Add to the same VM-on Photoshop arm; read `[2043-FETCH]` and its trailer. | Default-off, read-only and one-shot. It captures A0 at exact `r24=005891c8`, then waits for `r24=A0+2`. At that target dispatch it reads 16 bytes from the DR's NATMEM_EMU/software-shadow view and flat NATMEM with checked host copies, and compares the adjacent DR prefetch register `r27` with the alias word at A0+2. `prefetch=AGREE` authenticates the target's fetch view; `NO-TARGET-COVERAGE` does not prove the JSR returned or failed. This diagnoses the fetch view, not the caller's intent or the source of the handle. |
| Was the [#2043](https://github.com/khawkins98/NewSheep/issues/2043) callback value already in the PPC Memory Manager input? | `NS_JIT_TRACE_RING=1 NS_M18_2043_PPC_ARGS=1` | Add to the same VM-on Photoshop arm; pair `[2043-PPC-ARGS]` with `[2043-FETCH]` and UI-AUTH. | Default-off and read-only. The already-active pre-instruction JIT ring records at `500ee0bc` (only CTR=`3fa0df80`), `3fa0df84`, and `500f77ec` log incoming r3/r4/r5, r30, r2, stack, LR, and CTR, capped at eight per PC. The PEF-entry row also uses checked flat-RAM reads to follow r3 to its parent block's +0x18 nested handle and current pointee; this flat view alone does not authenticate a PPC MMU read. `NS_PROBE_PC` can be blind to this native/chained path even when the ring's `C` rows are present. The `ns` clock on both [#2043](https://github.com/khawkins98/NewSheep/issues/2043) observers uses the same monotonic nanoseconds as UI-AUTH, allowing event order to be checked; a register value alone does not identify its writer. |
| Which WDEF handle did the [#2043](https://github.com/khawkins98/NewSheep/issues/2043) PEF return before attaching it to an object? | `NS_M18_2043_WDEF_RETURN=1 NS_M18_2043_WDEF_HANDLE=402b0` | Arm on the ROM 9.0.1 v02.27, guest-authored VM-on, private Photoshop 9.2.2 clone. Optionally add `NS_JIT_TRACE_RING=1` for surrounding history; the exact native callback does not require the ring or `NS_JIT_INTERP_RANGE`. That range affects only the legacy compiler and cannot establish canonical IJIT coverage. | Default-off pre-instruction native `N` callback at PEF `$3fa47cfc` (`stw r30,0x7e(r31)`) in both JIT compilers, with `I`/`C` ring fallback when enabled. The JIT flushes architectural register state before the callback and resets host caches afterward. It counts **every site arrival even if the selector read fails**, prints the first eight and powers of two, and separately prints up to eight exact-handle matches. Each row includes wrapper `r29`, object `r31`, signed selector from wrapper+`0x1e` and ID (`selector >> 4`), returned handle `r30`, prior object/wrapper handle slots, handle pointee, up to 16 checked flat bytes, and the pointee's checked Figment REL header (`tag`, raw extent, backlink), checked live SysZone from the 68k low-memory view, and derived logical size or explicit `ZERO`/`INVALID`/`UNREADABLE`. A zero logical size means those visible bytes can be stale slack, not live resource payload. The high virtual wrapper is read through a checked, read-only PPC architectural data walk, with physical address and `ARCH`/`FLAT`/`UNREADABLE` provenance; low object and payload bytes remain checked **flat** RAM reads. The function may fall back to resource ID 0 when the requested ID differs, so the selector alone does not identify which lookup returned this handle. A malformed hex handle filter disables the witness. An armed line without a site row means **NO SITE COVERAGE**; a site row without `match=1` means **NO TARGET-HANDLE COVERAGE**. A callback can precede an instruction fallback, so it proves arrival at the boundary, not execution of the store. It does not show resource lookup internals or prove later descriptor use. |
| Did the [#2043](https://github.com/khawkins98/NewSheep/issues/2043) WDEF ID0 lookup already hold an empty handle, or did Resource Manager return one after a load decision? | `NS_M18_2043_WDEF_RESOURCE=1` | Arm only on ROM 9.0.1 v02.27 with a private guest-authored VM-on Photoshop 9.2.2 clone. This is an independent, default-off native callback; no ring or interpreter range is needed. | Exact pre-instruction `PRE`/`POST` rows at PEF `$3fa47c98` (first `GetResource('WDEF', id)` call) and `$3fa47ca0` (returned handle) in both JIT compilers. First eight and power-of-two site arrivals are printed, plus the first eight ID0 transactions. While those ID0 calls are pending, up to 32 Resource Manager boundaries are printed: `FORK-READ-STATUS` (`$3f8b67e4`, `r3`), `LENGTH-READY` (`$3f8b6818`, `r3` existing handle and `r4` loaded length), `RESLOAD-READ` (`$3f8b7154`), `RESLOAD-BRANCH` (`$3f8b72ac`), `REF-STORE` (`$3f8b73d4`), and `ALLOC-REQ` (`$3f93e8e0`, original `r4` requested size). Rows include signed lookup ID and transaction pairing, checked `ResLoad[$A5E]` and `ResErr[$A60]` from the labeled HEAVY EMU or flat low-memory view, System map handle/body, dynamically located WDEF0 reference ID/attributes/data offset/handle, and postlookup returned handle/pointee/REL header. The expected `$40000` SysZone is an in-band view control; a mismatch refuses map and REL interpretation. `SYSTEM-ID0` requires the WDEF type record, ID0 reference, and disk data-offset fingerprint observed in retained P/V RAM; `MISMATCH` or `UNREADABLE` must not be read as a missing resource. A valid nonzero WDEF127 return is the same-run positive control; an armed line without `PRE`/`POST` means **NO LOOKUP COVERAGE**, and no inner row means **NO INNER-PATH COVERAGE**. Native callbacks are pre-instruction and prove arrival, not completion of the following instruction. The map reads use checked flat RAM and the fingerprint identifies the known System reference; this observer does not prove disk I/O or map-chain priority. |
| Paged-MMU-aware live memory READ (a cell's value)? | `NS_M18_PAGED_READ=0xADDR[:len]` | `NS_M18_PAGED_READ=0x1fdfe374 SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label m --timeout 30` | Reads the current host/PML view; other readers expose different execution phases and backing views. Choose the reader by its stated contract, and do not equate this view with the DR-selected view. **⚠ `:len` is DECIMAL (`atoi`) and counts 4-byte WORDS, not bytes** — `:0x10` parses to 0 and clamps to 1 word; pass `:16` for 16 words (64 bytes). Capped at **1024 words = 4 KB** (raised from 64 on 2026-08-31). Read the dumped words back as 68k with `tools/dis68k.py --log <run>/boot.log --start 0xADDR`. **⚠ For EXECUTED NK code read the RELOC copy** (`0x00f1xxxx` = static `0x50xxxxxx` − `0x4f400000`), NOT the static copy — they can differ at the exact gating instructions (the executed-binary rule). **⚠ `MEASURED(IDENTITY)` = the CLASSIFIER said V=P — NOT that the guest NK's full DBAT/HTAB walk resolves that EA** (it short-circuits non-DBAT-extent EAs without the HTAB walk). Reads HOST backing — host-backed ≠ guest-NK-translatable. Self-validate vs a known cell. Read each value row's `phase` and `dump_seq`; the [catalogue contract](DIAGNOSTIC-INDEX.md) distinguishes early and conditional final samples, not coherent snapshots. |
| 68k INSTRUCTION/DATA STREAM at execution time? | `NS_M18_SNAP68K=0xPC[:0xLEN]` | `NS_PROBE_68K_ALLBANDS=1 NS_M18_SNAP68K=0x1006d298:0x60 SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label s --timeout 45` | dumps `LEN` bytes of guest RAM at the DR execution point (BE16 m68k words) — reads TRANSIENT loaded-System scratch (RoutineDescriptors, glue) that atexit/`PAGED_READ` see as zero. **⚠ arena-gated by default (blind to milestone-5 iRAM where the DR emulates 68k out-of-arena); pass `NS_PROBE_68K_ALLBANDS=1` to widen to any plausible 68k band** (shares the probe's env var; r24-plausibility gated, added 2026-07-19 [#311](https://github.com/khawkins98/NewSheep/issues/311)). Log-samples edge-transitions (hits 1,2,4,…) so the last dump is the steady state. |
| **Did a guest-authored VM-on 68k vector-4 error fetch from the same frame the guest mapped?** | `NS_M18_BOMB_PC=1` (optional `NS_M18_BOMB_PC_MAX=N`) | Use the full EDP Photoshop recipe and a private guest-authored ON clone; compare a same-binary canonical guest-default-ON control. | Default-OFF, read-only, first validated vector-4 frame and at most eight target-stream entries. `[BOMB-PC]` prints raw r24/r27, flat/snapshot/physical bytes, read-only PPC architectural data walk, and the guest FlatPageList descriptor plus valid InHTAB PTE or an explicit refusal. A guest map disagreement identifies a route defect; it does not prove that changing the route repairs the A0 pointer or reaches Finder. Summary liveness distinguishes an untriggered probe from a negative. The bounded target address is specific to [#1151](https://github.com/khawkins98/NewSheep/issues/1151)/[#1164](https://github.com/khawkins98/NewSheep/issues/1164) ON256; see `docs/archive/2026-11/planning/newsheep/2026-09-28-on256-vector4-probe.md`. |
| **Did Boot3 execute the pre-LoadVM C5 gate, and which loaded-System copy supplied it?** | `NS_M18_C5_FETCH=1` | Add to an otherwise minimal exact-ROM boot and shut down authentically. | Default-OFF, read-only, one-shot. It matches `0838 0005 0b20 6700 00f2` only in the arena's actual `NATMEM_EMU` fetch view and requires `r27` to equal the adjacent word prefetched by `lhau r27,2(r24)`. It reports logical EA, architectural physical translation agreement, `$0B20` bit 5, `$0B22` bit 1, liveness, candidates, mismatches, and a trailer. `translation=UNAVAILABLE` is explicit and is not physical-copy proof; a zero candidate count is meaningful only with nonzero `live`. Exact Boot3 sequence identity is ROM-family portable, but entry is deliberately left to `NS_M18_C5_PTCH`; exact v02.28 uses `ptch` 420, not the older source model's 42. |
| **Did relocated Boot3 reach `_GetVol` and its BootDrive copy?** | `NS_M18_BOOT3_TAIL_REACH=1` | Add alone to a minimal exact-ROM boot and preserve the authentic shutdown trailer. | Default-OFF and read-only. At the two cached dispatch seams and the postpublication uncached pre-execute seam, it admits reads only while the PPC dispatcher is genuinely inside the DR arena, then content-authenticates `42a8 0012 a014 31e8 0016 0210` in the actual `NATMEM_EMU` fetch view and requires `r27` prefetch agreement. It reports one-shot `CLEAR`, `GETVOL`, `PRE-STORE`, and `POST-STORE` reach plus the organic `BootDrive` snapshot. `PRE-STORE` and `POST-STORE` are execution boundaries, not reconstructed write results; a zero reached mask is meaningful only with nonzero `live`. Dynamic System-heap addresses are never identities. |
| **Did exact-v02.28 C5 obtain, execute, and consume its VM patch resource?** | `NS_M18_C5_PTCH=1` | Add alone to a minimal exact-v02.28 boot; preserve the authentic shutdown trailer. | Default-OFF and read-only. It content-authenticates C5's call to the shared lowercase-`ptch` helper, pairs `_GetResource` through an eight-deep exact-continuation LIFO, validates the returned Handle via its relocatable-block backlink and logical extent, then requires the helper's `jsr (a0)`, current master pointer, bounded content fingerprint, and fetched target entry to agree. Provider completion requires the saved continuation and restored post-RTS A7; merely leaving the provider range is never classified as a return. The provider's `+0x16` nested allocator has its own pushed-continuation/stack-restoration receipt, so its out-of-range entry cannot impersonate provider exit. The exact `+0x30 -> +0x3e4` selector-0 FE06 wrapper is separately content-authenticated and paired through its pushed return, restored A7, and live buffer/count stack arguments; D0 is an observed status only. `+0x42` and the outer return are reach receipts, not inferred outcomes. After authenticated post-init success, the descriptor lookup receipt records PREPARED only at the exact live `+0x127e` range producer, with the following `+0x1280` JSR and separately fetched displacement authenticated. PREPARED records the expected guest-owned D4 argument push and keeps the call count zero; a detour is not a call. Only entry at `+0x0dc2` with conserved A6/D4, the matching stack argument, exact post-push A7 and pushed `+0x1284` continuation promotes it to ENTERED and increments calls. Visible return requires the same restored A6/A7/D4. If chaining hides `+0x1284`, the full payload fingerprint, exact non-error control-flow preimage through the D2 push, and same A6/A7/D4 at `+0x12be` provide a separate structural return receipt without reconstructing D0. A later `+0x702c` D0 push and `+0x702e -> +0x0dc2` call is counted as a distinct positive callee-liveness control; its argument and valid entry/return accounting never complete or inflate malformed counts for the suspended primary invocation. After entry it retains the first 256 and a repeat-counted last-32 distinct `r24` offsets inside that extent, including a decode-cache pre-exec liveness count, and proves the exact helper return from the payload entry's saved return word plus restored A7. At the measured VBL tail it samples only the `$0160` test/post-set seams and `$08ee` cursor vector with 64 bounded state rows, then reads the exact `MOVEM; UNLK` A6-frame continuation; this distinguishes a missing producer from a real post-callback consumer. A VMGlobals publication is VERIFIED only at authenticated `+0x741e` with exact post-store A4 agreement; other `$0B78` writes remain intermediate errors. The observer also reports the bounded type-1/type-6 RAM descriptor census and `+0x7502..+0x750a` page-count decision. For range/heap failures, `INIT-RETURN`, `RANGE-INIT/LIST/NODE`, `PROVIDER-WIRE`, and the bounded `SYSZONE-FREE-*` census identify the exact provider return, page indices, lookup node, allocation size, zone header, and a cycle-checked 512-node maximum free span; aggregate free is never presented as proof that a contiguous allocation can succeed. The provider allocator seam separately records `$A71E` success and the exact `$A05C` selector-4 `LockMemoryContiguous` inputs/result, preventing a later disposed-pointer nil from being misattributed to heap allocation. It never changes a descriptor, argument, trap result, preference, VM state, or heap. The paired OSEvent/LockRng decision records remain bounded to exact continuations. The first organic post-payload `_Gestalt('vm  ')` continuation is retained as a downstream result when visible. The shipped v02.28 resource is ID **420**, not stale source-era ID 42. Drop/overflow/mismatch fields prevent a truncated or mispaired trace from looking complete. |
| **Where does the authentic StartVM activation transaction stop?** | `NS_M18_VM_ACTIVATION_LEDGER=1` | Add alone to an exact-v02.27 VM-on boot and preserve the SIGTERM/atexit summary. | Default-OFF and read-only, but **not a minimal-footprint observer**: this gate also enables the existing broad C5/ptch420 observer needed to establish payload ownership. Its 48-row fail-closed ledger records StartVM entry, capability/result boundary, VMGlobals post-store receipt at the actual following observer PC (with the authored store site separately identified), and one selector-0 FE06 VMDispatch frame. A one-use generation is minted only by the content-authenticated FE06+RTS wrapper and bound to the active StartVM generation. Entry must match the admitted v02.27 decoded-image word at relocated `00f18640`; a sampled live word never authenticates itself. The successful custom NanoKernel bridge is then content-authenticated in order at `00f18c28`, `00f18c2c`, `00f187bc`, `00f187c0`, `00f187c8`, and `00f18800`. A separate generation-bound final-fork receipt authenticates `00f18a74:408201bc`, snapshots diagnostic `r9/r6/CR0/r3` without predicting the branch from CR, and classifies only the actual next pre-exec word as `00f18a78:908106a8` (`SUCCESS-FALLTHROUGH`) or `00f18c30:80e106ac` (`ALT_ERROR6-TAKEN`). It neither advances nor satisfies the bridge FSM's still-expected `00f18c28`; duplicates and stale deliveries are inert, while a wrong opcode at an admitted boundary fails that diagnostic closed. The observer admits no third successor: if neither authenticated successor appears, the receipt remains `PENDING` and the result is INCONCLUSIVE because an interrupt or other execution may interpose. Only the later exact callback `6806da60:2c03ffff` at the saved r10 continuation authenticates bridge retirement and the live r3 result. Hook parity remains narrowly owned: under this gate both the legacy and canonical immediate-use A64 compilers split exactly those seven admitted bridge words plus the three final-fork words into real one-word leaders. Legacy immediate and deferred direct chains into them are refused; canonical blocks already neither chain nor publish and return through the dispatcher at each split. After `guest_instruction_jit_live_begin()` returns `EntryCompleted`, the immediate-use canonical dispatcher feeds that exact authenticated entry to the same observer once before compile/execute; entry faults never feed it. The saved-r10 arena callback remains on the uncached interpreter seam. There is no range, global no-chain, or interpreter override. Only the FSM's single currently expected PC or the diagnostic's current fork boundary is accepted; advancing either makes a duplicate callback from another route inert. `[VM-ACT-LEDGER] bridge-hook`, `[VM-ACT-LEDGER] final-fork`, and summary counters label which route supplied each accepted boundary. Containment alone is never promoted to executed-word evidence. Run `20260901-193216.29362` already proves the organic successful semantics independently of this ledger: the postpublication receipt authenticates the `00f18c28→00f2391c` anchor and its scheduler postanchor, and the saved callback reaches `6806da60` with `r3=0`, matching QEMU. The remaining ledger silence in that run is tooling blindness only, not a guest bridge mismatch. This is deliberately **not** called a SysV/BLR or integer-register-preservation seal: `00f18c30` is the error-6 `lwz` arm, while the successful path returns through the NanoKernel scheduler. The ledger token survives the broad C5 latch clearing at the DR boundary; a second dispatch, cross-generation or reused token, numeric-PC-only arrival, instruction mismatch, wrong continuation, overflow/drop, or bad bridge order freezes observation at its first failure. It then records shadow publication, StartVM epilogue, exact saved 68k caller continuation, and first following DR fetch. Silence without an authenticated StartVM entry is INCONCLUSIVE. It writes no guest state and does not imply that a pre-execution store retired. |
| **What is the first interpreted scalar arena load after StartVM owns shadow publication?** | `NS_M18_FIRST_INTERP_SHADOW_SCALAR_LOAD=1` | Add alone to an exact-v02.28 VM-on boot; it implicitly enables the activation ledger and its broad C5 observer footprint needed for authority. | Default-OFF, one-shot, and read-only. It emits `[FIRST-INTERP-SHADOW-SCALAR-LOAD]` only after the fail-closed StartVM ledger owns an authenticated shadow-publication receipt and a scalar interpreter load has a complete `READY` route. It reports actual PC/EA/width/MSR, reversed flag, assembled value, `B`ody/`T`ail/`E`MU owners, and the exact copied bytes used for that value—there is no logger reread. Generic scalar loads always report raw r16/r24 and the PPC word supplied to the interpreter decoder. Only exact PPC handler `680a5080` with actual decoder word `88900000` promotes those registers to DR A0/prefetch semantics. Before the one-shot claim, that authenticated handler checks the full `r24-2..r24-1` span against `[RAMBase,RAMBase+RAMSize)` and copies the 68k opcode from the canonical NATMEM_EMU execution view. Missing NATMEM, underflow, or an out-of-RAM span emits one bounded `CLIENT-UNAVAILABLE` line with its precise reason and leaves the receipt armed; a handler mismatch produces a raw-only receipt. The PPC word is never reconstructed through a second instruction fetch. Architectural PA is explicitly `unavailable`: this arena route precedes the canonical data-MMU transaction, so host pointer arithmetic is not forged into a guest translation. It excludes JIT loads, stores, and the bulk `ppc_data_arena_shadow_read_bytes` path used by vector loads; multiple/string instructions may qualify through their constituent scalar reads but do not carry generic-handler client context. It never infers client identity, scans, writes, retries after emission, or suppresses `PPC-ARENA-SHADOW` fatal validation. Silence is INCONCLUSIVE and cannot order this path against a JIT or vector bypass, even when the ledger proves publication. |

The C5 descriptor receipt authenticates the `+0x127e` producer by active RAM geometry: physical-zero
requires the authored `move.l d4,-(sp)` (`0x2f04`), while relocated RAM requires the armed range
adapter (`FE4A`). It never accepts both opcode shapes for one profile.

`NS_JIT_NO_CHAIN=1` can make the payload trajectory denser, but it is not a guarantee that every
68k instruction becomes a distinct observer boundary. The exact-v02.28 confirmation still did not
expose `+0x741e`; in that case `store_pre=0/store_post=0` means A4-at-store is inconclusive. The
independent `$0B78` byte dump remains valid evidence about the observed value, not proof that the
hidden store instruction itself was sampled.
| Is a `PAGED_READ`/`PROBE_PC` memory dump byte-reversed (bswap-corrupted), not just "missing"? | `tools/ss-corruption-scan.py --in DUMP --base 0xADDR` (offline, no boot) | `python3 SheepShaver/tools/diagnostics/ss-corruption-scan.py --in dump.txt --base 0x10053510` | Read-only classifier only — it flags *candidate* corruption (known-tag/pointer bswap, or a run of them), it does not itself identify the writer; confirm against an oracle (a `qemu-mondump.py` read of the same region) before concluding "corrupted vs never-written". See "Corruption-first playbook" below. |
| **Was a 68k PC REACHED? (non-perturbing, no crash risk)** | `NS_M18_REACH=0xPC[:d0,a1,sp,[0xADDR],...][;0xPC2,...]` | `NS_M18_REACH=0x5000118a:d0,a0;0xdeadbe00 SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label r --timeout 50` | **⛔ NOT A POST-VM-SHADOW-PUBLISH SURVIVOR (added 2026-09-02, [#1151](https://github.com/khawkins98/NewSheep/issues/1151)).** After `[NW-VM-SHADOW] INSTALLED`, `NS_M18_REACH` only works when **`NS_M18_VM_POSTPUBLISH_RECEIPT=1`** is also armed. Its two unconditional latch sites live in the **legacy** dispatch loops the publish routes away from (cited as `ppc-cpu.cpp:31464`/`:32212` when written — those line numbers have DRIFTED; resolve them with `python3 SheepShaver/tools/diagnostics/lane-visibility-audit.py`); the post-publish arena copy in the `interp` lane fires only inside `ns_m18_vm_postpublish_receipt_postanchor_active()`, which is gated on `if (other_scope)` — i.e. on the receipt being enabled and past its anchor. Proven same-binary/same-medium/one-variable: receipt **off** reproduces a whole published "missing selectors" difference set; receipt **on** dissolves it, boot outcome unchanged (ledger `1151-SELECTOR-WRITERS-ABSENT`). **⛔ Every 68k reach measurement taken across the VM-shadow publish without that receipt armed is a NON-MEASUREMENT — a MISS proves nothing.** Otherwise: **near-zero-overhead reach latch** — prints `[REACH] 0xPC HIT (first obs #N, in-arena hits=K) FIELD=VAL…` or `MISS` per target at exit. Unlike `NS_PROBE_68K`, has NO per-visit register dump and does NOT crash the race-sensitive NewWorld boot. **⚠ THE `r24=leader+2` TRAP — a leader-address target systematically false-MISSes.** Arm at `leader + 2`, or use `NS_DR_R24_STREAM`. Full explanation, the same-run leader-vs-`+2` proof, and why every leader-address `MISS` is SUSPECT: [§ Hard-won caveats](#hard-won-caveats-read-before-trusting-any-output), above in this file. **Register capture (`:reglist`, D0..D7/A0..A7, plus active DR `sp` = gpr1) is r24-staleness-aware:** it fires only at a GENUINE in-arena DR dispatch (running PPC block in `0x68060000..0x6806ffff`); the captured value is the well-defined **block-entry / PRE-execution** 68k regfile, labeled `[regs @obs #M, DR-arena, pre-exec]`. At an A-line trap (e.g. `_Gestalt`) r24 goes stale during the native excursion — if a target is only ever seen there (never at an in-arena dispatch) the capture is FLAGGED `[REGS UNRELIABLE: r24-stale at native/A-trap seam …]` instead of presented as truth (refuses to lie). **To read POST-trap results, probe the NEXT 68k instruction:** e.g. `0x50001188` (the `_Gestalt` trap) captures pre-exec `D0='ppcf'`, while `0x5000118a` (next insn) captures post-trap `D0=0` (noErr), `A0=0x3` (feature word). Use semicolons to separate targets when registers are used; the bare-reachability latch (no `:reglist`) latches on any r24 match (proven non-perturbing). **Guest-memory fields (`[0xADDR]` in the field list):** capture a 4-byte guest long (big-endian) at the same in-arena staleness guard as a register field — honors the `NATMEM_EMU` 68k low-mem page so `[0x220]` (MemErr) and `[0x2a6]` (SysZone) read correctly. Example: `NS_M18_REACH=0x50049b26:a0,[0x220]`. **⛔ `in-arena hits=K` IS A SAMPLE COUNT, NOT AN EXECUTION COUNT (corrected 2026-09-04, [#1166](https://github.com/khawkins98/NewSheep/issues/1166)).** `K` increments when `r24` is observed equal to the target **at an in-arena DR dispatch boundary**, so it inherits the same block-boundary/prefetch bias as `r24` itself: sampling density varies per ADDRESS with how the JIT happens to split blocks around it. Proven by three DOMINANCE VIOLATIONS in a single run (a `bne` that can only be reached by falling through an `addq` counted 60,639 vs 26,048; two adjacent instructions differed by 2.3x) — [`I1166-REACH-COUNTS-ARE-NOT-EXECUTIONS.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-REACH-COUNTS-ARE-NOT-EXECUTIONS.md). **A HIT still proves reachability** — that is what the latch is for. **Do NOT** compare `hits=` between different addresses, read it as "loop iterations", or derive any per-event rate from it. ⇒ **For anything that must COUNT, use `NS_DR_R24_STREAM`** (ordered `r24` tokens, counted offline, order preserved). **LAST-iteration snapshot:** when the target is reached more than once, a second `[REACH] 0xPC LAST [LAST @obs #M, DR-arena] FIELD=VAL…` line reports the FINAL in-arena dispatch's field values — useful to see the stall state, where a first-hit-only capture shows only the first observation. |
| **What TYPE of thing is at a guest address?** (code vs data vs RD vs PEF) | **⚠ TOOL GAP — planned `NS_M18_CLASSIFY`** (named 2026-06-29, PR [#157](https://github.com/khawkins98/NewSheep/issues/157)) | Planned: `NS_M18_CLASSIFY=0xADDR` reads first 2 words and applies a magic-number decision tree. Without it, every "is this code or data?" question costs 2–4 probe boots. **Manual rules (use until tool exists):** `0xAAFE????` = MixedMode RoutineDescriptor (data blob — DECODE_TRACE will always report 0 hits); `Joy!peff` = PEF header; address in `0x50000000–0x5fffffff` = ROM; `0x68??????` = DR/MacOS.elf arena; `0x10??????` = System RAM. Read the first word with `NS_M18_PAGED_READ=ADDR:1` and check before assuming the address is executable code. **Session lesson (2026-06-29):** `0x10053af8` was assumed to be 68k code; it was a MixedMode RD — cost 4 boots to identify. | `NS_M18_PAGED_READ` (first-word check) | TOOL GAP (planned) |
| **Does the guest NK actually TRANSLATE this EA (the full DBAT+HTAB walk KCall#1 `0x503154b8` does)?** | ⚠ **TOOL GAP — no faithful query yet** (named 2026-06-20) | owed: a query that reads `[KDP+0x320]` + the guest HTAB and walks them — do NOT wire `pml`'s hardware-BAT shadow (it diverges from the NK's `[KDP+0x320]` software table). | `NS_M18_PAGED_READ`'s IDENTITY verdict is NOT this answer. Until built, verify translation by the NK's *behavior* (DECODE_TRACE the resolve branch), not a host reproduction. |
| What does a REAL boot do here / recover a real value? | QEMU mac99 oracle (`tools/qemu-rig.sh` + `qemu-mon.py`) | `SheepShaver/tools/qemu_oracle/qemu-rig.sh` then `python3 SheepShaver/tools/qemu_oracle/qemu-mon.py --disasm 0xADDR`; for a media-matched comparison, pre-verify an APM disk's ROM and set `QEMU_DISK_IMAGE=/path/to/disk.dsk` | **under-used.** Behavioral oracle only — never cite its MMIO addresses for our machine layer — QEMU MacIO sits at `0x80000000`, not `0xF3000000`, and its Cuda model services ticks internally without exposing VIA IFR bits to the guest, so "the guest never reads this MMIO" is a property of the model. Scope limits: [`ORACLE-STRATEGY.md`](../../docs/planning/newsheep/ORACLE-STRATEGY.md). Disk mode is `snapshot=on`, boots `-boot c`, and deliberately stamps `ROM=from-disk`: the caller must prove ROM identity before comparing ROM PCs. |
| What store/load does a REAL boot do at addr X (PPC-readable, defeats the gdbstub gap)? | QEMU TCG memwatch plugins (`tools/qemu-memwatch-plugin.c`, PC-armed variant `qemu-memwatch-arm-plugin.c`, multi-range trajectory variant `qemu-memwatch-traj-plugin.c`) | build the plugin, load via `QEMU_EXTRA_ARGS="-plugin /path.so,addrs=LO:HI[,...],access=w\|r\|rw,readregs=1,stopn=N" qemu-rig.sh`; logs `[MEMWATCH-TRAJ] seq=N st\|ld addr/old/new/pc` | NEW 2026-06-20; closes "lldb can't read PPC state through QEMU's gdbstub". Behavioral oracle caveats apply. Memory: `newsheep_qemu_memwatch_oracle`. **⚠ GOTCHA (2026-07-05, cost 2 dead-instrument boots):** the traj plugin's `qemu_plugin_outs` goes to QEMU **stdout, which is block-buffered when redirected to a file** — so if `qemu-rig.sh` leaves QEMU running (it does), the banner+hits **never flush** and you see **0 hits / no `install:` banner** even when it armed. Force the flush: route with `-D <file> -d plugin` (per-line) **or** use `stopn=N` (QEMU exits at the Nth hit → clean flush). `stopn=1` + `-trace ide_atapi_cmd_read` is the recipe for "how many disk reads before the first write to X" (leg-a/leg-b provenance). Match on `vaddr` (virtual), not physical. |
| Who CALLED into this native PPC worker ACROSS a 68k<->PPC MixedMode switch? | QEMU MixedMode-piercing pair (`tools/qemu-rsp-ppc.py` RSP client + `tools/qemu-mmtrack-plugin.c` shadow-stack plugin) | RSP: `python3 SheepShaver/tools/qemu_oracle/qemu-rsp-ppc.py 0x500e2544` (halts, dumps GPRs; forward-step to read r24). Plugin: `QEMU_EXTRA_ARGS="-plugin /tmp/qemu-mmtrack-plugin.so -d plugin" MMTRACK_TARGET=0x500e2544 MMTRACK_ARENA_LO=0x68000000 MMTRACK_ARENA_HI=0x68100000 SheepShaver/tools/qemu_oracle/qemu-rig.sh` | NEW 2026-07-06 (born S40/[#101](https://github.com/khawkins98/NewSheep/issues/101) to name the CFM connect caller-chain into `0x500e2544`). Naive LR back-chaining dies on the synthetic `0xfe..` MixedMode returns; both pierce it FORWARD. READMEs: `SheepShaver/tools/README-rsp-ppc.md`, `README-mmtrack.md`. **⚠ CAVEATS:** (1) mmtrack arena band must span the whole emulator blob `0x68000000-0x68100000` (narrow 0x6806x core = spurious frame/insn); (2) a blob-exit `r24` can be a DATA pointer, not a code PC — validate by disasm (e.g. `0x0006fee2` = parcel-image data ptr, not a PC); (3) `qemu-rsp-ppc.py` — QEMU RESUMES on client disconnect, so relaunch per session. |
| Is a divergence a JIT codegen bug? | `NS_JIT_VERIFY=1` (differential interp-vs-JIT) | `NS_JIT_VERIFY=1 NS_JIT_VERIFY_PC=0xLO:0xHI SheepShaver/tools/ss-slot-boot.sh --profile <profile> --label v --timeout 120` | **under-used.** EXTREMELY slow; scope with `NS_JIT_VERIFY_PC=LO:HI` (hex range; see the instrument records). Settles "JIT bug vs not" definitively. |
| Make a storm/fault diagnosable? | clean-halt vectors (`NS_M18_HEAVY_*` vec-halt) | see the `NS_M18_HEAVY_*` knobs below | parks a wild branch cleanly (one frame, then spin) so the dispatcher probe reports exception# + faulting PC instead of a masked SIGSEGV. |

> **Probe blindness.** Each tool is blind to the other world's PCs: `NS_PROBE_PC`
> keys on PPC block-entry PCs, `NS_PROBE_68K`/`NS_DR_R24_RING` on 68k PCs. A probe
> that "never fires" is usually pointed at the wrong world — see
> [Which engine runs your code — probe blindness](#-which-engine-runs-your-code--probe-blindness-read-before-trusting-a-silent-probe).

### ATA AIM AddBus frontier profile

Use `tools/ss-slot-boot.sh --profile heavy-ata-aim-addbus` for the hermetic [#316](https://github.com/khawkins98/NewSheep/issues/316) acceptance
configuration; do not reconstruct its gates ad hoc. It forces the [#350](https://github.com/khawkins98/NewSheep/issues/350) notification HLE off and enables
the read-only `NS_M18_ATA_ACCEPT` observer. With locked APM media, acceptance requires the guest's real
`NativeATAMgr` TVector to receive PB version 2 / selector `0x93`, ATA command order
`EC > 0x91 > 0x20`, a `'BD'` drive-8 boot VCB, and Finder. The profile deliberately omits media. Append
`--env 'NS_M18_ATA_IMAGE=/dev/fd/9'` and open fd 9 from a read-only
Apple-partitioned raw image; never point automated frontier boots at a writable system disk. Run the
same image under QEMU with `snapshot=on`.

When `NS_M18_ATA_ACCEPT` is armed, each retained `[ATA-ACCEPT-CALL]` chronology row includes
`ticks=<hex>` captured from low-memory `Ticks` immediately before the real `NativeATAMgr` call.
This makes AddBus-to-GetDevConfig latency measurable without treating log order or host time as a
guest-clock proxy. At exit, `[ATA-ACCEPT-DCE]` also follows refnum `-54` through
the guest Unit Table and prints the DCE, direct driver image, flags, position,
and storage; an invalid handle/DCE is fail-loud as `UNAVAILABLE`. These fields
are observation-only and absent when the observer is off.

**RETIRED (`#2871 Phase C / #3509`):** `NS_M18_ATA_AIM_RELOC_V2P` was deleted from shipping
emulator/host paths once Coherent Memory translation superseded static V=P NK relocation; it
appears only in legacy census notes and `ns_m18_addresses.inc`. (Previously it applied PatchROM's
three-word V=P replacement to the expanded live NK copy at `0x00f18cf8`.) The host
CFM/DriverLoader/AddBus harness and its nested trace gates were also deleted by [#316](https://github.com/khawkins98/NewSheep/issues/316); their old
logs are historical evidence, not available diagnostics.

For late lifecycle work, `NS_M18_ATA_CMD_RING=N` retains only the last N ATA
command-register writes and dumps them at exit. Each record includes the command,
Features/Sector Count/LBA/Device inputs, exact issuing PPC instruction PC (resolved
at access time via `ns_device_access_guest_pc` since [#3161](https://github.com/khawkins98/NewSheep/issues/3161), holding no dispatch observer
bit), and Status/Error before and after execution. `1` selects 64 records and the maximum is 256. Unlike
`NS_M18_ATA_TRACE`, it does not spend its budget on boot-time status polling, so
it is suitable for comparing Finder-idle with an authentic Shutdown Manager run.
It is observation-only and default-off.

`NS_M18_ATA_CALLER=N` (default-OFF, read-only, exit-only, max 320) answers a
different question: **who submitted the command.** At each command-register write
it takes an ARCHITECTURAL register snapshot (the shared `powerpc_registers` file,
reached through the MMIO device callback that the JIT, the interpreter, the
guest-data-MMU path and the Mach-fault path all converge on, so it is engine-blind
rather than a JIT-only site) and walks the PowerPC stack back chain, printing the
submitting call stack, the outermost frame's contents, and an elapsed timestamp.
`NS_M18_ATA_CALLER_FROM=M` retains the window `[M, M+N)` instead of the tail, for
an arm whose interesting ordinal is early in a long stream.
⚠ **Read the per-record control before reading a record.** The AArch64 register
allocator can leave a GPR live only in a host register, so the architectural copy
is stale for short-lived registers. Each record prints `CTL=OK` or `CTL=BAD` from
`r28 == the taskfile base && lr == 0x000b4234` (registers the driver loaded from
memory long before the store); a run whose records are all BAD prints
`INCONCLUSIVE` and is not a measured zero. The separate `r0hit` flag is the
deliberately-failing demonstration: `lbz r0,0x27(r31)` / `stb r0,0x70(r28)` are
adjacent, so r0 is never spilled and that check fails by construction.
The stack it recovers on this ROM terminates at a Mixed Mode **switch frame** (an
odd back-chain word) — see `docs/archive/2026-11/newworld-boot/I1151-ATA-PRODUCER-NAMED.md`.
It then **crosses that boundary**: masking the odd word gives the caller's 68k A6,
and the record additionally carries the 68k `LINK A6` frame chain (`k68_ra=RA@FP`,
up to 12 frames) plus 64 bytes of 68k code centred on each frame's return address
(`kcN_at`/`kcN`), so the whole 68k caller stack can be disassembled offline with
capstone in `CS_ARCH_M68K` big-endian. It also prints the raw switch-frame window
(`sf_ptr`/`sf_words`), the frame below it (`below`), and 24 words of the outermost
PowerPC frame. Decoded result: `docs/archive/2026-11/newworld-boot/I1151-68K-CALLER.md`.
⚠ Every read is bounded to mapped RAM/ROM (`ata_caller_readable`). An earlier
version used a loose `< 0x70000000` bound and **SIGSEGV'd two park runs at ATA
command 47** by dereferencing a garbage recovered return address; an observation
site must not be able to kill the run it observes.

`NS_M18_ATA_ACCESS_RING=N` instead retains the last N reads and writes across
the complete ATA taskfile and dumps them only at exit. Each `[ATA-ACCESS]` row
records the exact issuing PPC instruction PC (`pc=%08x`, resolved at access time
since [#3161](https://github.com/khawkins98/NewSheep/issues/3161) without arming any dispatch observer bit; the `[ATA-ACCESS-RING]`
header prints `pc_source=access`), offset, width, architectural value, and the
Status, current-command, INTRQ pending/asserted, and FIFO index/length transitions.
Use it when the question is what the final in-service PIO handler is actually
waiting on: Status reads acknowledge INTRQ, AltStatus reads do not, and Data
reads advance the FIFO. Consecutive identical accesses are one row with an
ordinal range and repeat count, so one uninterrupted tight poll does not evict
its preceding row; interleaved multi-register poll cycles still consume rows.
`1` selects 64 rows and the maximum is 256. It is a default-off observer: since
[#3161](https://github.com/khawkins98/NewSheep/issues/3161) it holds no dispatch observer bit (`[JIT-FASTPATH]` stays `LIVE`), though
the armed ring lock still adds host work on ATA accesses. It does not read an
extra register, drain Data, clear an interrupt, or print on the bus path.

For an authentic shutdown UI capture, set
`NS_E2E_SHUTDOWN_PAUSE_AT_MODAL=1` before sending SIGUSR1. The harness still
posts the real ADB Power key and waits for the guest-created modal to remain
present for 30 idle cycles (avoiding the early WindowRecord edge before its
DITL/buttons are live), but it does
not send Return. Drive the visible dialog through SDL/VNC (optionally locating
its controls with `NS_UI_DUMP_DIR`). This diagnostic does not invoke
`_ShutDown`, choose a button, or author a guest result.

The pause point lives inside the `OP_IDLE_TIME` guest idle hook (`emul_op.cpp`'s
`SynchIdleTime` patch). This works on OldWorld boots, and also on admitted NewWorld ROMs
(directly verified live on a v02.27 boot) — an admitted ROM's sealed cutover installs the
same `OP_IDLE_TIME` seam via its own independent site (`rom_compat_plan.hpp`), separate
from the legacy `patch_68k()` patcher. Only a genuinely *unadmitted* NewWorld ROM (no
sealed-cutover fallback) whose legacy pattern matcher also fails to recognize its
JSR-based trap shape ([#1187](https://github.com/khawkins98/NewSheep/issues/1187)) would actually lack this hook and hang to your own timeout
instead of failing cleanly.

### ATI MEM_CNTL low-byte state

The optional ATI device intrinsically implements the source-backed replacement
for the retired Round-92--95 ordinal probes. Fresh `MEM_CNTL+0x140` byte reads
remain census `0xff`; the model does not invent a hardware reset value.
After a guest byte, halfword, or dword write covering that lane, only the
documented writable fields in logical bits 7:0 become valid and persist.
Dword callback values are converted from physical PCI byte order before
extracting the low lane. Reserved bit 2 retains census-one; wider reads and
status fields remain census-only. The summary reports
`mem_cntl_low_byte=valid/value`. The low-byte selector and earlier reset-default
experiment are removed. They and the ordinal selectors remain only in the
investigation record; they are not accepted runtime configuration.

`EXT_MEM_CNTL+0x144` similarly begins as unknown census `0xffffffff`. The
bounded implementation recognizes only the exact guest dword author measured
in the Apple driver (`logical 0x0000d56a`, physical callback `0x6ad50000`) and
returns that value to later exact dword reads. A conflicting width or value
invalidates it. Partial-lane merge, reset defaults, reserved-bit behavior, and
other values remain unmodeled. The summary reports
`ext_mem_cntl=valid/physical-value`.

`MEM_SDRAM_MODE_REG+0x158` intrinsically recognizes only the measured
physical dword author `0x32003200`, returns it at the immediately following
read, accepts only the resulting reset-pulse writes `0x32003200`,
`0x32003280`, `0x32003200`, and returns the final guest-authored value at later
exact dword reads. A wrong width, value, overlap, or order clears the staged
state. It does not perform an SDRAM reset or supply timing, readiness, reserved
bits, fresh state, or generic register persistence. The BAR2 summary reports
`sdram_mode=stage/physical-value`. In plain terms, the model remembers the
driver's exact dword but does not pretend to implement the DRAM operation that
dword requests.

The ATI census recognizes exact initial `W+0xe0/4=00000000`, returns byte `e0`
(documented writable bits 4:0 plus census-one reserved bits 7:5), then
accepts/returns only the measured `e4` and `e8` byte sequence. A wrong
overlapping width, value, or order clears the state. The summary reports
`config_cntl_low=stage/value`. This lets the driver read its own selection; it
does not byte-swap BAR data or implement upper, revision, fresh, or alternate
CONFIG_CNTL semantics.

The ATI census recognizes exact physical `W+0x50/4=00ffffff`, follows only
byte-lane `+0x51` reads/writes `ff->fb->fe`, and invalidates a wrong
overlapping width, value, or order. The summary reports
`crtc_pix_width=stage/value`. Bits 2:0 of that physical lane are documented
logical `CRTC_PIX_WIDTH` bits 10:8. This lets the driver read its own 15bpp
selection before replacing it with 32bpp; it does not create a mode, timing,
scanout, or pixel.

The ATI census intrinsically recognizes only the measured physical dword sequence at
`DAC_CNTL+0x58`: author `020100ff`, three reads around comparator-enable
writes, then the final disable write. Documented read-only `DAC_CMP_OUTPUT`
bit 7 stays census-one while the exact guest-authored writable fields persist,
producing reads `820100ff,8a0100ff,8a0100ff` and writes
`8a0100ff,820100ff`. A wrong overlapping width, value, or order invalidates
the sequence. The summary reports `dac_cntl=stage/value`.
In plain terms, the driver can inspect its DAC setup, but this diagnostic does
not pretend that a monitor, palette, or DAC generated output.

The accepted backed-media result completes guest AddBus and then IDENTIFY and `0x91`, before issuing
the first CHS taskfile: device/count `a0/01`, sector/cylinder `01/0000`, command `0x20`. Core99's MacIO IDE aperture is
little-endian; Sheep swaps only multi-byte Data-port values at the big-endian PPC bus boundary. A raw-HFS
image starting `LK` is correctly rejected by `.ATALoad`'s Driver Descriptor Record check; use an existing
Apple-partitioned image starting `ER` to exercise the partition map without altering source media.

With `NS_M18_IPL_MIRROR`, the relocated NK EXT `rfi` boundaries transport the guest-authored EDP+0x70
value immediately instead of waiting for a decrementer poll. v02.13 admits its sealed direct
`0x00f21570` return and, only when returning to the arena, its scheduler/context-restore
`0x00f1f8d0` return. `[IPL-MIRROR-RFI]` names a value-changing copy and, with
`NS_M18_EXT_EOI_RING=1`, `[IPL-MIRROR-ALT]` retains the first two alternate visits plus the
first 16 actual alternate copies; both are bounded and do not change the transport decision.
On the authentic A/B (`_CONNECT=0`,
`_ADDBUS=0`, no `DT_BLOB`) the ROM now transfers and executes the selected LBA-64 driver, assigns
BootDrive 8, and links a drive-queue entry. The fullest measured run services 419 sectors and reports
balanced source-0x0d raises/IACKs/EOIs/lowers 597/597/597/597. A late-armed stream and snapshot can be
combined:

```text
NS_DR_R24_STREAM=/tmp/sheep-ata-rfi.r24 \
NS_DR_R24_START_PC=0x5019d5dc NS_DR_R24_STREAM_MAX=10000 \
NS_DR_R24_ALLOC_SNAPSHOT=1
```

`NS_DR_R24_ALLOC_SNAPSHOT` is default-OFF and requires both an `NS_DR_R24_STREAM` path and a nonzero
`NS_DR_R24_START_PC` that genuinely arms.
It prints only at exit, so the live boot is not line-I/O-perturbed. It records the pre/post `$A71E`
request/result, bounded allocator walk, DDR source words and exact misaligned load, a bounded D3 timeline,
final-read PB and geometry, full 68k registers, flat NATMEM/NATMEM_EMU/paged views at `A098`, checksum,
driver call, and driver entry. Raw r24 is executing PC+2. The memory views are observers, not guest
translation claims; `paged soft=0` reports the local PML classifier, not a full replay of every NK
translation path.

Current evidence closes the suspected misaligned-load bug: the load produces D3=64, but Sheep's former
direct-external-interrupt `r11=SRR1` preload changed it to `0xd032` across the next A-line excursion. The
real physical 0x500 vector preserves r11. With the false preload removed, the final command reads LBA 64,
the driver executes and enumerates the drive. Use the snapshot and ATA trace to verify those transitions;
do not use them to justify filling the buffer or overriding the LBA, DQE, or VCB. The current open state is
post-enumeration: BootDrive and a DQE exist, but no VCB/mount or blue crossing does. A shared-anchor QEMU
differential localizes the next split to StartLib's `GetStartupDevice` predicate: compare its parsed
bootpath, registry identity, drive/refnum, and matcher result; do not manufacture a match or VCB.

For the QEMU interrupt-sequence differential, `MMTRACK_PC_EVENTS=P[@WORD],...` applies Rule-0 rebasing and
`MMTRACK_PC_EVENTS_RAW=P[@WORD],...` uses exact QEMU virtual PCs. Always use the optional exact instruction
word for high-address ROM events: OpenBIOS reuses those virtual ranges, and unguarded PC matches produced
false pre-ROM hits. `MMTRACK_PC_EVENTS_MAX=N` bounds the line-ordered `[MMTRACK-PC]` stream. The current
oracle shows IDE edge -> fallback IACK -> queued/main re-entry -> EOI; see
`/private/tmp/qemu-ata-irq-rawpc-20260722/qemu.log`.

### How the tools connect — the verification workflow (the can't-lie discipline)

The tools above compose into one loop; the order matters because each guards a different failure mode:

1. **Pre-flight: `check-build-fresh.sh`.** Never trust a boot whose binary is stale. (Foot-gun guard.)
2. **Boot via the slot protocol** (`ss-slot-boot.sh`) — never global-`pkill`; `--env` is SPACE-separated;
   multi-value `;`-lists (`NS_M18_PAGED_READ`, `NS_M18_DECODE_TRACE`) go in the SHELL env, not `--env`.
3. **Ask each layer with the tool that measures THAT layer — never one proxy for all:**
   - *Control flow / "which branch did the NK take?"* → `NS_M18_DECODE_TRACE` on the **actual** exit PCs
     (it records a bounded V2 hook observation; its zeros remain UNMEASURED). NOT "did r24 advance" — that's downstream of the decision.
   - *68k path* → `NS_DR_R24_RING`; *68k regs* → `NS_M18_SNAP68K` / `NS_PROBE_68K`.
   - *A cell's value* → `NS_M18_PAGED_READ` (but read the Blindspot: IDENTITY ≠ NK-translatable).
   - *PPC block-entry regs* → `NS_PROBE_PC` (mind the arena/relocated blindness).
4. **Two-method before banking (truth-protocol):** a static-disasm claim + a live measurement must agree;
   a live flip must be reproduced; the QEMU oracle is the ground-truth for "what does a REAL boot do."
   A diagnostic's *absence* is not a measured 0 (`marker-absent`).
5. **When the right tool doesn't exist, BUILD it — but verify the tool itself can't lie** (e.g. the
   pre-XLATE `NS_M18_NK_XLATE` gap named above — now realized as Coherent Memory `NS_M18_XLATE` —
   had to read `[KDP+0x320]`, not the HW-BAT shadow, or it would mislead). A subtly-wrong
   instrument is worse than none. **Reassess this matrix at each milestone boundary.**

### Worked example — the ftentox / F-line case

Concrete walkthrough of the "how did the 68k reach here?" loop, using the real
68k FP transcendental (`ftentox`) path.

1. **Symptom.** A boot stalls or faults near 68k floating-point setup and you
   want the 68k path that led in.
2. **Capture the 68k PC ring** (envs go BEFORE the wrapper; `ss-slot-boot.sh`
   `--env` is SPACE-separated if you use it instead):
   ```
   NS_DR_R24_RING=1 NS_TERM_DUMP=1 SheepShaver/tools/ss-slot-boot.sh \
       --label ftentox-debug --timeout 30
   ```
3. **Read the dump.** `NS_DR_R24_RING` prints the raw ring (machine-parseable,
   8 hex PCs/line) followed by the symbolized tail:
   ```
   [R24RING] 1487 transitions recorded (showing last 1487, oldest first; ...)
    5000002a 500000b6 5000aa10 5000aa2c 500081f8 500081ba 500075d0 5000afb4
    ...
   [R24RING-TAIL] last 24 distinct 68k PCs (newest last), symbolized via ADDRESS-CODEX:
     500081ba  jsr(a2) SANE-float vtable
     500075d0  ftentox (transcendental)
     5000afb4  NKHWInfo 'Hnfo' check
   ```
4. **Look up the name** in
   [`docs/newworld-boot/ADDRESS-CODEX.md`](../../docs/newworld-boot/ADDRESS-CODEX.md):
   `0x500075d0` = "ftentox (transcendental)", §5 ROM milestones.
5. **Pick the next tool per the table above** — e.g. `NS_PROBE_PC` for the
   register file at the surrounding emulator block, or the QEMU oracle for what a
   real boot does there.

Note: arena/HEAVY-only addresses (`0x6806xxxx` emulator code, the `0x44…` NATMEM_EMU
regime) are on the **HEAVY path** (gated `NS_M18_HEAVY_68K`, merged to `main` 2026-06-27).

**Truth-protocol tie-in.** A diagnostic's *absence* is not a measured 0
(marker-absent != measured-0): confirm the marker is emitted **and** measured in
the right context (right base, right KDP, right world) before concluding. Prefer
tools that self-report liveness (the `[DR68K] first instruction` line, the HB
`blocks` counter, the probe's `visit=N`) and validate the reader against a known
cell before trusting a new read. Which probe a given address needs is settled by §"Which engine
runs your code — probe blindness" below and by `SheepShaver/tools/diagnostics/classify-probe-target.py`,
which disassembles the bytes instead of guessing from the address prefix.

## JIT fast path: is this run slowed by a diagnostic?

**Check this before quoting any timing, CPU or instruction count from a boot.**

```sh
SheepShaver/tools/diagnostics/ss-fastpath.py path/to/boot.log          # one verdict per log
SheepShaver/tools/diagnostics/ss-fastpath.py --require-live boot.log   # exit 1 unless LIVE
```

Generated code jumps block to block through an inline jump cache ([#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4). Every one of
those probes first loads the dispatch observer mask (`ns_dispatch_observe.h`) and returns to the
C dispatcher while it is non-zero, so that an armed observer still sees every block. One
diagnostic that sets a mask bit therefore turns the jump cache off for the whole run and puts
every dispatch on the cold observer path. The guest still boots and passes. It is slower, and
nothing about the outcome says so.

| Where | What it prints |
| --- | --- |
| Exit | `[JIT-FASTPATH] when=exit state=LIVE\|OFF\|UNMEASURED\|DISABLED probe_hits=... probe_miss_mask=... held_now=... held_while_off=... off_checks=...` |
| Heartbeat | ` fastpath=OFF(<bits>)` appended to an `[HB]` line whose interval was off. Absent otherwise. |
| First off heartbeat, and again when the held bits change | `[JIT-FASTPATH] WARN state=OFF when=hb held=<bits> ...` |
| e2e runner evidence: `installer-run-evidence.json`, `installed-target-check.json`, `make e2e`'s `timing.json` | `bootLogReceipts.jitFastPathLine` / `jitFastPathState` / `jitFastPathHeld`, and a stderr line when it says OFF (`SheepShaver/e2e/sse2e/fast_path.py`) |

| State | Rule | Read it as |
| --- | --- | --- |
| `LIVE` | Probe hits outnumber observer-mask misses | The product's dispatcher. |
| `OFF` | Observer-mask misses outnumber hits | A diagnostic held the mask. Do not use the run as a speed baseline; name the arm by the held bits. |
| `UNMEASURED` | Fewer than 1,000,000 probes, or no receipt | Too short to call, an interpreter run, or a log cut before any heartbeat. Not a pass. |
| `DISABLED` | `NS_JIT_JUMP_CACHE=0` | The switch is off by request. |

The held bits are the `NS_DOBS_*` names. `ss-fastpath.py` prints what arms each one. The common
ones: `PROBE_PC` (`NS_PROBE_PC`), `PROBE68K` (`NS_PROBE_68K`), `BOOT_PHASE`
(`NS_BOOT_PHASES`), `JIT_PROFILE` (`NS_JIT_PROFILE`), `JIT_VERIFY` (`NS_JIT_VERIFY`) and
`BLOCK_OBS` (the `NS_M18_*` block-observer banks), `NM_TRACE` (`NS_NM_TRACE`:
`--nm-reader trace` on `run_newworld` or `run_installed_target_check`, which is also
`run_newworld`'s choice off the `*-v0228` profiles; both runners' defaults read the Notification
Manager queue through `NS_NM_QUEUE` instead, which holds no bit, so `make e2e` is `LIVE`, [#3175](https://github.com/khawkins98/NewSheep/issues/3175)).
(`TRACK_PC` was retired in [#3161](https://github.com/khawkins98/NewSheep/issues/3161) — `NS_PIC_TRACE`, `NS_M18_ATA_TRACE`, `NS_M18_ATA_CMD_RING`,
`NS_M18_ATA_ACCESS_RING`, and `NS_VIA_TRACE` now resolve exact issuing guest instruction PCs
at device-access time without arming any dispatch observer bit; `ss-fastpath.py` retains the
historical `TRACK_PC` hint for pre-[#3161](https://github.com/khawkins98/NewSheep/issues/3161) logs.)
`GUEST_TICKS` alone is normal in the first
seconds of every boot: the route is held until the guest's Ticks producer is first reached. The
heartbeat suffix and the warning stay silent for it, and those early misses still count in the
exit line's `probe_miss_mask=`.

RAM-target jumps ([#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4 stage 4, `NS_JIT_JUMP_CACHE_RAM`, default on) are probes too: their hits
are in `probe_hits=` and the RAM stub's mask misses in `probe_miss_mask=`. The tool's fallback adds
the `[JIT-ILOOKUP-RAM] phase=exit` counters (`hits=` plus the IR=0 arm's `hits_ir0=`, [#3218](https://github.com/khawkins98/NewSheep/issues/3218)) and the
HB `ilk_ram_hits=` and `ilk_ram_ir0_hits=` fields.

Limits. The verdict is derived from probe counters. It does not measure how much slower an OFF
run was; compare matched arms for that. A `LIVE` whole-run verdict can hide an observer that was
armed for part of the run, which is what `off_checks=` and the per-heartbeat suffix are for.
A killed run has no exit line, and the tool then judges the last heartbeat and says so. Logs from
binaries older than [#3110](https://github.com/khawkins98/NewSheep/issues/3110) have no `[JIT-FASTPATH]` line, and the tool falls back to the
`[JIT-ILOOKUP]` exit counters (`hits=0` with a large `miss_mask=` is OFF).

Why this exists: the [#3110](https://github.com/khawkins98/NewSheep/issues/3110) install baseline was profiled for two days with the fast path off.
The packaged install runner sets `NS_M18_ATA_ACCESS_RING=256` on every boot as failure
evidence, and the ring armed block-PC tracking. Those runs recorded 0 arena probe hits against
3.4 billion on a direct boot without the ring. [#3110](https://github.com/khawkins98/NewSheep/issues/3110) split PC tracking off behind a separate
flag, and [#3161](https://github.com/khawkins98/NewSheep/issues/3161) retired block-PC tracking (`NS_DOBS_TRACK_PC` and `NS_M18_ATA_ACCESS_RING_PC`)
entirely by taking the exact issuing guest instruction PC directly from the active MMIO access
path so device diagnostics keep `[JIT-FASTPATH]` `LIVE`.

## MMIO hot-site patching: did device accesses stay on the fault path?

A JIT guest load or store to device space (the ATA Data port above all) first takes a host
Mach fault; `mmio_machfault.cpp` emulates it on the exception thread with the emulation thread
stopped, about 7 microseconds each. After 8 faults at one native site the JIT rewrites the site
into a call to the MMIO thunk (then `[MMIO-SITE-DIRECT]` serves the exact ATA Data shape). A
site that is never rewritten pays the fault on every access for the life of its code. Before
[#3174](https://github.com/khawkins98/NewSheep/issues/3174) that happened by chance: the per-site count table was never cleared and refused new sites
once dead code filled their neighbourhood, and sites more than 128 MiB into the 256 MiB code
cache were out of BL range of the only thunk. Packaged 9.2.2 copy-only installs measured
`dev-ata jit_faults=` from 9 thousand to 8.7 million across otherwise identical runs, which
confounded every timing and instruction comparison of that era.

| Where | What it prints |
| --- | --- |
| JIT init | `[MMIO-SITE-PATCH] policy=reach\|legacy stride_mib=64 site_capacity=4096\|256`, then `[MMIO-SITE-PATCH] raw_load=on\|off` (`refusal_census=armed` when `NS_JIT_MMIO_REFUSAL_CENSUS=1`), then `[MMIO-SITE-PATCH] site_id=on\|off` |
| Exit, after the `[MMIO]` bus stats (`when=crash` on the signal path) | `[MMIO-SITE-PATCH] when=exit policy=... faults= patched= unpatched= warming= table_full= out_of_range= registry_full= swap_contract= no_thunk= unavailable= outside_cache= evicted= recounted_after_evict= stale_reclaimed= thunks_laid= far_patches= sites_live=N/cap raw_load=on\|off raw_load_patched=` |
| Exit, right after that line | `[MMIO-SITE-ID] when=exit site_id=on\|off lookups= hits= misses=`, followed (only when `multi > 0`) by `[MMIO-SITE-REFUSAL-OVERLAP] when=exit multi= no_thunk= registry_full= out_of_range= swap_contract=` |

Every JIT device fault lands in exactly one bucket, so `faults=` equals the sum of the regions'
`jit_faults=` and `unpatched = faults - patched` is the count that paid the host fault. Because
the primary refusal buckets are checked in fixed precedence order (`no_thunk`, `registry_full`,
`out_of_range`, `swap_contract`), every backpatch refusal increments the non-exclusive per-reason
counter (`no_thunk=`, `registry_full=`, `out_of_range=`, `swap_contract=`) for each predicate that
fired (single-reason or multi-reason), and refusals where two or more predicates fire
simultaneously also increment `multi=`. `[MMIO-SITE-REFUSAL-OVERLAP]` is emitted whenever
`multi > 0`, so later buckets cannot silently undercount.

| Field | Meaning |
| --- | --- |
| `patched` | The fault that rewrote a site (no device access on that fault; the site re-executes as a thunk call). |
| `warming` | Below the 8-fault threshold. About 7 per patched site is normal; much more means sites keep being recompiled or evicted (see `evicted=` and `recounted_after_evict=`). |
| `table_full` | Legacy only: the count table refused the site, which stays on the fault path for the rest of the run. The [#3174](https://github.com/khawkins98/NewSheep/issues/3174) defect. |
| `out_of_range` | No thunk copy within BL range. Legacy: any site beyond 128 MiB. Reach: should be 0. |
| `registry_full` | The patched-site registry (cleared only at a full cache reset and at JIT exit, [#3259](https://github.com/khawkins98/NewSheep/issues/3259)) is at `sites_live` capacity. |
| `swap_contract` | A width>1 load site not followed by its paired REV, refused because `NS_JIT_MMIO_PATCH_RAW_LOAD=0`. With the default it is patched as a raw load instead, so this should be 0. |
| `no_thunk` / `unavailable` | No thunk laid / no backpatcher linked. Should be 0 in a JIT build. |
| `outside_cache` | The faulting PC is not generated code. Never patchable. |
| `evicted` / `recounted_after_evict` / `stale_reclaimed` | Reach only: a live count displaced by a busier set / a displaced site that re-faulted in the same generation and had to restart from 1 (distinguishes harmless dead-code churn from set starvation by permanently refused sites) / a slot reused from an older cache generation. |
| `thunks_laid` / `far_patches` | Thunk copies laid past the base copy, whole run / patches that used one of them. |
| `raw_load` / `raw_load_patched` | The raw-load policy, and how many sites were patched as raw loads (a subset of `patched=`). |

**Byte-reversed loads (`raw_load`).** The JIT follows every guest load wider than a byte with a
REV of the same register, because guest memory is big-endian, except `lwbrx` and `lhbrx`: a
byte-reversed load is exactly the host's little-endian `LDR`, so no swap is emitted. The patcher
used to require that REV (the "swap contract": it NOPs the REV and the thunk returns the
architectural value), so every byte-reversed device read stayed on the fault path. On Mac OS
9.2.2 that is the NanoKernel's OpenPIC interrupt-acknowledge read: `swap_contract=` equalled the
`[PIC] iacks=` count, about 806 thousand faults per install. Such a site is now patched with
one word and the thunk returns exactly what the `LDR` would have loaded, on the device path, the
direct-guard path and the non-device replay, so the instruction after it runs unchanged.
`NS_JIT_MMIO_PATCH_RAW_LOAD=0` restores the refusal; the install runner forwards it as
`NS_E2E_INSTALL_MMIO_PATCH_RAW_LOAD=0`. Stores never had this contract: `stwbrx`/`sthbrx` sites
were already patched.

**Thunk site lookup (`site_id`, [#3242](https://github.com/khawkins98/NewSheep/issues/3242)).** Every thunk call has to find its site's registry
record, keyed by the return address. Until [#3242](https://github.com/khawkins98/NewSheep/issues/3242) that was a binary search over up to 4,096
sorted sites, about 1.5% of emulation-thread time in a 9.2.2 install copy. Now a direct-mapped
table keyed by a hash of the site address names the record. A hint is used only when its index
is below the live count and that record's site is this site, which is the same test the search
applies. Anything else falls back to the search and refills the slot. The table is cleared at
every full cache reset. `[MMIO-SITE-ID]` counts `lookups=` (thunk calls) in both modes and
`hits=`/`misses=` when it is on, so `hits + misses = lookups`. Many misses mean sites are
sharing slots or being re-sorted. `NS_JIT_MMIO_SITE_ID=0` restores the search on every call.
The install runner forwards it as `NS_E2E_INSTALL_MMIO_SITE_ID=0|1`.

**Which sites were refused.** `NS_JIT_MMIO_REFUSAL_CENSUS=1` (default off; the runner's
`NS_E2E_INSTALL_MMIO_REFUSAL_CENSUS=1`) adds `[MMIO-REFUSAL-CENSUS]` lines after the exit line:
per refused native site and reason, the refusal count, the decoded access, the word after it,
the first and last guest EA and the owning guest block. With `NS_JIT_FATAL_MAP=1` it also names
the guest instruction (`src=`, `src_op=`); otherwise `src=UNMEASURED`. Sites still warming and
faults outside the code cache are not in it.

`NS_JIT_MMIO_PATCH_REACH=0` restores the pre-[#3174](https://github.com/khawkins98/NewSheep/issues/3174) behaviour (never-cleared 1,024-entry table,
one thunk, 256-site registry) as a rollback and matched control; the packaged install runner
forwards it as `NS_E2E_INSTALL_MMIO_PATCH_REACH=0`. Limits: the buckets are global, not per
device, and say nothing about the cost of a site after it is patched (`[MMIO-SITE-DIRECT]`
`hits`/`misses` do). A new native incarnation of the same guest code is a new site and is counted
from 1 again. Logs from binaries before [#3174](https://github.com/khawkins98/NewSheep/issues/3174) have no `[MMIO-SITE-PATCH]` line; report
`dev-ata jit_faults=` beside any instruction or time figure from them.

## Translated-access fast hit path (`[XLATE] fast hit`, `REPORT fast_hit`)

Under Coherent Memory every legacy-JIT guest data access is emitted with the [#3174](https://github.com/khawkins98/NewSheep/issues/3174) WP6 fast hit
path by default: `[XLATE] fast hit armed=1 (NS_JIT_XLATE_FAST_HIT, #3174 WP6; default)` at the
first such emission. `NS_JIT_XLATE_FAST_HIT=0` emits the older overlay instead (rollback and
matched control); the install runner forwards it as `NS_E2E_INSTALL_XLATE_FAST_HIT=0|1`. Both
choose the same route for every access, so `[XLATE] REPORT jit{data_misses fills keep_route
slow_exits}` count the same events either way; the hit path itself has no counter. At exit,
`[XLATE] REPORT fast_hit{armed= sites= adrp= abs_table= bytes_per_site= overlay_sites=
overlay_bytes_per_site=}` gives the sites emitted by each emitter and their base-selection bytes
(the caller's access instruction excluded). `abs_table=` above 0 means the TLB table was out of
ADRP range or not page-aligned for those sites (correct, three instructions longer). Limit: with
the fast path on, `REPORT jit_bytes{of_which_slow_exit=}` prints 0 because that census does not
count the fast path's slow exit; read `fast_hit{bytes_per_site}` instead. Design:
[`docs/planning/2026-11-20-XLATE-FAST-HIT.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/2026-11-20-XLATE-FAST-HIT.md).

## Terminal heartbeat

A liveness + stats line printed to **stderr** (and mirrored into the diag log file) on a
decaying cadence: **every 10s for the first minute of guest execution, then every 60s**.

```
[HB 30s] blocks=812M (28.4M/s) comp=3214 | jNK=89M jDR=655M jRAM=8M jARN=0 j2i=12K | rss=412MB cpu=98%
[HB 12m] blocks=4.1G (29.1M/s) comp=3514 | jNK=...                                | rss=455MB cpu=97%
```

| Field | Meaning |
|---|---|
| `blocks` / `(M/s)` | block dispatches by this C loop, and the rate since the last HB. Blocks entered by a direct chain, and (default on since [#2966](https://github.com/khawkins98/NewSheep/issues/2966)) by a ROM-target `blr`/`bctr` jump, are not counted; `ilk_hits=` at the end of the line counts the jumps (absent under `NS_JIT_JUMP_CACHE=0`). Arena jumps are `ilk_arena_hits=` and, while the RAM-target stub is laid, RAM-target `bclr` jumps are `ilk_ram_hits=` (IR=1) and `ilk_ram_ir0_hits=` (IR=0, [#3218](https://github.com/khawkins98/NewSheep/issues/3218)) (see below) |
| `comp` | JIT-compiled block count (JIT mode only) |
| `jNK/jDR/jRAM/jARN` (or `iNK/iDR/iRAM/iARN`) | blocks executed per region: nanokernel/toolbox ROM, 68k DR emulator (static ROM window), guest RAM, HEAVY/LLE relocated DR arena (`0x68000000-0x68100000`) |
| `j2i` (or `i2j`) | JIT↔interpreter dispatch transitions |
| `rss` | host process resident memory (current Mach RSS on macOS, current `/proc/self/statm` resident pages on Linux; other Unix hosts fall back to peak `ru_maxrss`) |
| `cpu` | % of one core used since the last HB (user+sys) |

**`jARN`/`iARN` ([#324](https://github.com/khawkins98/NewSheep/issues/324)):** on HEAVY the DR (68k) emulator runs relocated to the arena, not
the static ROM window — before this field existed, that execution fell into the internal
OTH ("wild PC") bucket, so `jDR` always read `0` on HEAVY (misleadingly, as if the DR
emulator never ran) and the OTH-region anomaly check fired on essentially every HEAVY
boot. `jARN`/`iARN` is the real HEAVY DR-emulator liveness signal; `jDR`/`iDR` keep their
original meaning (static-window execution — still `0` on HEAVY, correctly, since HEAVY
doesn't use that window). Since [#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4 stage 3b (default on) `jARN` counts only arena entries
that reach the C dispatcher: about 25M to READY on the 9.2.2 installed target instead of about
215M, because arena-to-arena taken `bclr` jumps go block to block (`[JIT-ILOOKUP-ARENA] hits=`,
HB `ilk_arena_hits=`). Since stage 3c (default on) arena-to-arena taken even-CTR `bcctr` jumps
(the 68k emulator's opcode-table and handler dispatch) go block to block too, counted separately in
`[JIT-ILOOKUP-ARENA] bcctr_hits=` (with `sites_bcctr=`, `bcctr_miss_<reason>=` and
`bcctr_refused_<reason>=` on the same line); HB `ilk_arena_hits=` is the sum of both arena probes'
hits. Read liveness from `jARN` plus those hits; `NS_JIT_JUMP_CACHE_ARENA_BCCTR=0` restores the
3b count and `NS_JIT_JUMP_CACHE_ARENA=0` the pre-3b count.

**RAM-target jumps ([#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4 stage 4, default on).** Under Coherent Memory a taken `bclr` whose
target is IR=1 RAM code that is already translated and still mapped where it was compiled jumps
block to block through one shared stub at the start of the code cache, instead of returning to
C. The stub asks the dispatcher's own question: the fetch-class memo entry for the target page at
the current TLB epoch (class 2, key = frame page | mode), then the block-front entry with that PC
and key, complete and live. Those jumps are not in `blocks=` or `jRAM`, nor in `[JIT-ILOOKUP]
hits=`/`miss_range=`. Receipts: `[JIT-ILOOKUP-RAM] ram_tgt=<effective>
(NS_JIT_JUMP_CACHE_RAM=<switch> ...)` at JIT init; `[JIT-ILOOKUP-RAM] phase=ready|exit armed=
sites_bclr= hits= miss_<reason>= refused_<reason>= stub_words=` beside the other jump-cache lines,
where the miss reasons are `not_ram mask flags flush xlate gap ir memo_tag memo_epoch memo_class
front_empty front_pc front_key incomplete code chain` and the refusals `switch nk_copy_access
unarmed front_off no_stub`; HB `ilk_ram_hits=`. `NS_M18_NK_COPY_ACCESS=1` turns the stub off for the
run (`ram_tgt=0 refused=nk_copy_access`): its custody force has no observer-mask bit the stub could
see. The `[XLATE] REPORT jit{fetch_admit_* fetch_refuse_*}` counters count C dispatches only, so
these hits (like direct and cross-page chains) are not in them. A memo or front-slot miss is normal traffic (the next C dispatch
refreshes the memo), not an error. `NS_JIT_JUMP_CACHE_RAM=0` restores the stage-3c count. Design,
contract and evidence: `docs/planning/2026-11-19-RAM-TARGET-JUMP-CACHE.md`.

**IR=0 RAM-target jumps ([#3218](https://github.com/khawkins98/NewSheep/issues/3218) stage 2, `NS_JIT_JUMP_CACHE_RAM_IR0`, default on).** The same stub
serves a taken `bclr` whose target is reached with MSR[IR]=0 (on a 9.2.2 install, NanoKernel code at
`0x00fxxxxx`) by the dispatcher's IR=0 rule: the target at or above `0x00c00000` (the S1 low-memory
view), inside RAM, and the block-front entry with that PC, key = page | 0, complete and live; and
never once v02.27 vector custody has opened (a one-way run-time latch; the arm is also not laid at a
layout that finds a committed v02.27 ROM, which is a convenience, not the guarantee). Those jumps are
not in `blocks=`, `jRAM` (the NanoKernel's code is a RAM PC; `jNK` counts ROM blocks) or
`[XLATE] REPORT jit{fetch_admit_ir0}`. Receipts: `[JIT-ILOOKUP-RAM]
ram_ir0=<effective>[ refused=v0227|no_stub] (NS_JIT_JUMP_CACHE_RAM_IR0=<switch> ...)` at JIT init;
on the `phase=ready|exit` line, after `stub_words=`, `hits_ir0= miss_ir0_<reason>= ir0= ir0_refused=`
with the reasons `vector low range front_empty front_pc front_key incomplete code chain`; HB
`ilk_ram_ir0_hits=`. `hits=` stays the IR=1 count and `miss_ir=` counts only IR=0 targets refused
because the arm is not laid (switch off or v02.27). `NS_JIT_JUMP_CACHE_RAM_IR0=0` lays the stage-1
stub word for word; `NS_JIT_JUMP_CACHE_RAM=0` removes both. Design and evidence:
`docs/planning/2026-11-20-RAM-JUMP-CACHE-STAGE-2.md`.

Pure interpreter mode (`NS_USE_JIT=0`) prints the `i*` variants so the two modes compare
directly. Interpreter fallback blocks in a JIT-enabled run remain in the detailed `[INTERP]`
diagnostic-log accounting, but do not emit a second terminal heartbeat beside the authoritative
JIT line.

For controlled performance measurements or automation that deliberately needs no periodic
diagnostic output, exact `NS_JIT_NO_HEARTBEAT=1` suppresses the 5 s diagnostic-log records,
terminal/mirrored heartbeat, boot-stall check, and HOT-PC/HOT-68K sampling at both execution
sites. It does not change guest execution or counter maintenance, and explicitly armed ring
dumps, memory dumps, and periodic `NS_SEED_MEM` checks remain live. The default is observable;
unset, `0`, and malformed values do not silence evidence. Do not enable quiet mode when a run's
acceptance depends on heartbeat or stall output. The default diagnostic log is not opened solely
for a quiet periodic pass, though another armed diagnostic may still open it.

**Silence is a signal**: a fully-hung dispatch loop produces *no* HB lines (the heartbeat
is driven by block execution). If lines stop appearing, the loop is frozen.

**`ticks=` — is guest Ticks moving? ([#2604](https://github.com/khawkins98/NewSheep/issues/2604), NewWorld only, always on).** The NewWorld suffix
ends with ` ticks=<[0x16a]>(+<delta since last HB>) tkw=+<tick-thread wakes> own=<host|guest>`.
The first HB prints `(+?)`/`tkw=+?`: no delta exists yet, which is not a zero. When `$16a` did
not move across the window *while this engine retired blocks*, it adds
`[SUSPECT: Ticks frozen x<consecutive HBs>: <cause>]`, with cause one of `tick thread silent`
(no `tick_func` wake completed: host timer, scheduler, or a paced `NS_GUEST_CLOCK` that stopped
publishing), `tick inhibited` (machine restart), `host rider retired, guest writer silent`,
`rider wrote but $16a did not move`, or `tick thread live, rider wrote nothing`. The sample is
taken on the CPU thread, so it stays live when the tick thread is what stopped — unlike
`[TICK-HEALTH]`, which prints only at a normal exit (or with `NS_TERM_DUMP=1`). Limits: it is
the host view of `0x16a`; it says the word moved, not that it moved at 60 Hz (judge `+delta`
against the window); and under VM-on the legacy `blocks` counter can stop while arena lanes
run, which makes a frozen word read as unjudged rather than FROZEN. Contract:
`src/include/ns_tick_live.h`; test: `src/machine/test_ns_tick_live.cpp`.

**`ata=` — did the disk get commands, and were its interrupts taken? ([#2604](https://github.com/khawkins98/NewSheep/issues/2604), NewWorld with
`NS_M18_DEV_ATA` on, always on).** Just before `ticks=`, the suffix carries
` ata=id:<IDENTIFY> rd:<READ cmds>/<sectors>sec pkt:<ATAPI PACKET> irq:<INTRQ asserts>(p<pending>a<asserted>) clr:<cleared before IACK> nien:<0|1> 0d=r:<raises>/i:<IACKs>/e:<EOIs>`,
cumulative since launch. `id`/`rd` flat while the guest runs means the driver issued no I/O;
`irq` or `0d r` rising while `0d i` stays flat means interrupts were raised but never taken;
`p1a0` means the device has an interrupt pending that nIEN is masking. `clr` counts
`[ATA-ERR] irq-cleared-before-iack` events: a Status read that dropped an interrupt the PIC had
not yet IACKed ([#2604](https://github.com/khawkins98/NewSheep/issues/2604)/[#2524](https://github.com/khawkins98/NewSheep/issues/2524)). `nien` is devctrl bit 1 as last written (1 = the device holds
INTRQ masked); `[ATA-ERR] irq-lowered-by-nien dev= owner_dev= cmd= cmd_seq= (count=)` records a
nIEN write that dropped a live INTRQ with no IACK ([#2617](https://github.com/khawkins98/NewSheep/issues/2617); it does not show the PIC had not
already latched the edge). `0d` is OpenPIC source
0x0d (IDE0), which other models can also drive, so it need not equal `irq`. It does not say a
command succeeded (`[ATA-ERR]` and the exit `[ATA]` summary do). The exit summary never prints
for a killed run; this line does. Contract: `src/include/ns_ata_hb.h`.

**`picst=` and `ipl=` — where a parked interrupt is stuck ([#2604](https://github.com/khawkins98/NewSheep/issues/2604)).** Right after `ata=`:
` picst=ctpr:<CTPR> rsd:<raised bitmap> svc:<in-service bitmap> 0d:<M|E>` (bitmaps in hex,
bit N = OpenPIC source N; `0d:M` = IDE0's IVPR mask bit is set) when the PIC is on, then
` ipl=<live>/<forge>`, the 68k interrupt-level halfword at the NanoKernel's live EDP+0x70 and at
the forge EDP+0x70 the arena 68k emulator reads (`NS_M18_IPL_MIRROR` bridges them). `ipl=` is
absent until the NK publishes its live KDP. Reading a park: a source left in `svc` with `pic`
`out:0` is an IACK without an EOI and blocks every source of equal or lower priority; `0d:M`
or a CTPR at or above the source's priority is a gate; `live != forge` over two heartbeats is a
post or retirement one side never saw. Unlocked loads from other threads: read two identical
heartbeats, not one. A SIGTERM'd run prints no exit `[PIC]` summary (measured 2026-10-22), so
these fields are the only record of a killed hang.

Implementation: `src/kpx_cpu/src/cpu/jit/aarch64/jit-heartbeat.hpp`, called from the two
existing 5s heartbeat sites in `ppc-cpu.cpp`. Test vectors (`NS_TEST_HEX`) exit in
milliseconds and never produce HB lines.

## NewWorld boot-progress readout (`[NW-PROG]`)

Emitted once at **atexit** (so it fires on clean exit AND on `NS_TERM_DUMP=1`
SIGTERM; on a SIGSEGV the handler's atexit path also reaches it *if* the crash is
late enough). Replaces the former single `[PROGRESS]` line (renamed 2026-06-13).
Each signal is on its **own greppable line** — tag is the stable key, value is
third-column-scored, context is inline so the line is self-documenting:

```
[NW-PROG config]   profile=newworld  opt-in: PIC=1 CONSUME=1 CGRP=1  (newworld cluster defaults implied)
[NW-PROG nk-stage] program_max=8  OK    highest NK PROGRAM# delivered (j2i Start68k path)
[NW-PROG dr68k]    dr68k=1  OK    68k DR emulator entered; 0=never started
[NW-PROG sched]    dec_expiries=5  PARK  scheduler liveness: 5-6=long-park, >=40=baseline-healthy, >=200=milestone-done
[NW-PROG irq]      irq_fired=0  NONE  interrupts delivered to 68k world; 0=none yet, >=1=delivery live
```

| Line | Key | Score vocabulary | Source |
|---|---|---|---|
| `config`   | profile + opt-in gate env | — | `MachineProfileIsNewWorld()` + `getenv` |
| `nk-stage` | `program_max=N` | `OK` (≥8) / `LOW` | `SheepExcMaxProgramSlot()` |
| `dr68k`    | `dr68k=N` | `OK` / `NONE` | `SheepDR68KStarted()`: 1 once a legacy-JIT block-entry hook saw a block inside the DR arena `[0x68060000,0x68070000)` |
| `sched`    | `dec_expiries=N` | `DONE` (≥200) / `OK` (≥40) / `PARK` | `g_virt_clock.dec_expiries` |
| `irq`      | `irq_fired=N` | `OK` (≥1) / `NONE` | `g_exc_consume_stats.fired` |

Raw `key=val` tokens are preserved so existing greps and the plans' "`dec_expiries≥200`"
phrasing still match. Emitter: `main_unix.cpp` atexit lambda (alongside `[FB-DIRTY]`).

`dr68k` and the one-shot `[DR68K] first instruction` line share one gate: a block-entry hook
seeing a block inside the DR emulator arena, the same test `[PROGRESS hwm]` uses. Before [#2848](https://github.com/khawkins98/NewSheep/issues/2848)
both fired on the first JIT block of any run, so they read `dr68k=1` on research-flat runs where
no 68k code ran. When no arena block is seen, the process prints
`[DR68K] NON-MEASUREMENT: ...` at exit. `dr68k=0` then means "not observed by this lane", not
"never started": a profile that runs 68k code outside the NewWorld arena is invisible to it.

**Standing signal — `make nw-northstar`** (`SheepShaver/tools/diagnostics/nw-northstar.sh`): boots
the all-on cluster via the slot protocol, captures this readout, and appends a
`[NW-PROG verdict]` line. **Report-only by default** (always exits 0 — wire it into
review/gates as an *observe* line, never a failing gate); `--gate` makes it assert the
frontier checkpoint, `--history FILE` appends a trend TSV.

> **The boot is non-deterministic — a bare SIGSEGV is NOT a regression.** ~half of all-on
> runs take a *post-EXT frontier crash* (SIGSEGV at a variable `ea`, after `EXT delivered
> #1`, often before this readout prints); the rest park clean. The crashing branch made
> *more* progress. `nw-northstar` therefore classifies by **durable in-boot markers**
> (`[DR68K] first instruction`, `EXT delivered #1`), not by SIGSEGV presence or the
> maybe-absent atexit readout: a crash at/after the frontier → `ok(post-frontier-wall@ea)`,
> a crash with DR never starting → `REGRESSED`. The original rationale is archived in
> [`NW frontier boot is non-deterministic`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/LEARNINGS-2026-06.md#2026-06-13--nw-frontier-boot-is-non-deterministic-a-bare-sigsegv-is-not-a-regression).
> Advance the durable frontier marker as later
> milestones move it forward.

## Warning matrix (anomaly detection)

Each heartbeat evaluates these rules. Findings append to the line as
`[SUSPECT: ...]` (yellow) or `[WARN: ...]` (red); the worst finding colors the whole
stderr line (ANSI, only when stderr is a TTY — redirected output and the log file always
get plain text).

Numeric values are single-sourced by the named `HB_*` constants in
`src/kpx_cpu/src/cpu/jit/aarch64/jit-heartbeat.hpp`; the table references those symbols so a
threshold review starts from the code that enforces it.

| Signal | 🟡 SUSPECT | 🔴 WARN | Failure signature it catches |
|---|---|---|---|
| **Execution rate** | < `HB_RATE_SUSPECT_FRACTION` of running average | < `HB_RATE_WARN_M` after `HB_RULE_WARMUP_S` | guest stopped making progress |
| **Compile freeze** (JIT) | unchanged `HB_COMPILE_SUSPECT_HBS` while rate > `HB_COMPILE_ACTIVE_RATE_M` | unchanged `HB_COMPILE_WARN_HBS` | repeat-loop hang — same compiled blocks cycling forever (the extension-loading-hang signature) |
| **JIT↔interp transitions** | > `HB_TRANS_SUSPECT_PER_S` | > `HB_TRANS_WARN_PER_S` | dispatch thrash (the pre-DR-JIT 2.4M/s bottleneck signature) |
| **Wild PC** (OTH region) | any growth since last HB | > 1/`HB_OTH_WARN_DIVISOR` of window blocks | guest executing outside RAM/ROM — corrupted PC |
| **Memory (RSS)** | > `HB_RSS_SUSPECT_FACTOR` after `HB_RSS_SUSPECT_WARMUP_S` | > `HB_RSS_WARN_FACTOR` of initial, or > `HB_RSS_WARN_MB` | leak / code-cache runaway |
| **CPU utilization** | < `HB_CPU_SUSPECT_PCT` after `HB_RULE_WARMUP_S` | < `HB_CPU_WARN_PCT` | process starved or waiting — e.g. host timer death (VBL) |

### Rules that are deliberately ABSENT

**"Same PC across consecutive heartbeats" is NOT a warning rule and must not be added.**
The heartbeat samples the PC at a point in time; the hottest PC in the system (the
nanokernel exception dispatcher at 0x50313d34) recurs across samples by chance. An entire
wrong "deadlock" theory plus a guest-corrupting fix was built on this misreading; the retraction is
preserved in the archived
[`session 5 journal`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/LEARNINGS-2026-06.md#2026-06-02-session-5-part-2--retraction-the-deadlock-theory-was-wrong).

### Guards / known limitations

- No rules fire on the **first** heartbeat (no baseline yet)
- Rate and CPU rules need 30s of warmup (boot start is legitimately erratic)
- Rules whose inputs are unavailable (RSS/CPU sampling failure → shown as `rss=? cpu=?`)
  silently skip — missing data never produces a warning
- **Post-boot desktop idle** may yellow-flag the rate rule (an idle guest legitimately
  slows down). Treat SUSPECT as "look", not "broken".
- Thresholds are first-pass guesses encoded from archived early-JIT observations. If a healthy boot
  shows color, tune the thresholds in `jit-heartbeat.hpp` and update this table — both
  copies of the matrix (this file + the header comment) must stay in sync.

## ROM inspection (rom-inspect)

Standalone tool to check whether a ROM file would be accepted, without launching the
emulator. Shares the decode + type-detection code with the emulator via
`src/include/rom_decode.hpp`.

```bash
cd SheepShaver
make inspect-rom ROM="/path/to/Mac OS ROM"      # build + inspect
# or directly:
./rom-inspect/rom-inspect "/path/to/Mac OS ROM"
# or build the current immutable #391 compatibility-plan slice:
./rom-inspect/rom-inspect "/path/to/Mac OS ROM" --compat-plan
```

Reports the on-disk format (raw / CHRP-LZSS / CHRP-parcels), decode success, the
nanokernel ID bytes at decoded `0x30d064`, and the detected ROM type. Exit code `0` if
decode + type-detection pass, `1` if rejected, `2` on IO error.

`--compat-plan` additionally scans the same configured ROM container for its unique 32-bit
big-endian PowerPC Trampoline ELF, reuses the production ELF parser, derives the entry/load
footprint and OF-CI shim, validates the measured R2/initial-stack launch ABI and a fixed-geometry
manifest of active NewWorld zero/`kckc` patch-space reservations, and checks intended ranges for
overlap. It aggregates `missing`, `ambiguous`, `schema-unknown`,
`input-range`, `preimage`, `branch-reach`, and `overlap` errors without modifying either input.
After a `COMPLETE` builder-sealed plan, it rechecks the full decoded image, complete ROM container,
exact compatibility profile, every decoded-ROM validation span, and every write preimage, then
commits all writes plus the eight required runtime publications to an ephemeral private result, or
returns neither image nor complete manifest on any refusal. Publication validation requires the
exact owner site, typed name, and derived value. Arbitrary site-vector checks return only a
non-authoritative validation result; a complete manifest requires the trusted-plan collector, and a
committed private result requires private apply. Neither
the input nor a disk file is changed. `COMPLETE` and `COMMITTED` from `rom-inspect` are explicitly
offline verdicts and neither is a boot verdict. Normal pinned v02.27 startup now builds the same
sealed plan independently and consumes its private result as described below.

**Scope — important.** Without `--compat-plan`, the tool models `DecodeROM()` and `PatchROM()`'s
**type detection** only. With the flag, the current plan models the complete mutation/no-write
transaction of `patch_nanokernel_boot`/`patch_68k_emul`/`patch_nanokernel`/`patch_68k` for the
admitted NewWorld acceptance profile, but it still does not model later `PatchROM()` compatibility
scaffolding or guest execution.
A ROM can pass type-detection here and still be rejected by a later unmodeled compatibility step
or fail during guest execution — and the emulator shows the **same** "Unsupported ROM type" alert
for *any* `PatchROM()` failure (`main.cpp:162`), which is misleading. So "type-detection OK" means
"not rejected for format/type," not "guaranteed to boot."

### Exact-ROM production cutover (`[ROM-COMPAT-CUTOVER]`)

Normal NewWorld startup for exact admitted identities `ed26a1ef` (v02.24), `ec86128e` (v02.27),
and `ecc6f29a` (v02.28) consumes [#391](https://github.com/khawkins98/NewSheep/issues/391)'s sealed transaction. It requires the complete 87-site
production-profile plan, privately validates and applies all 1,636
writes, and then publishes the exact 4 MiB image plus eight required runtime values together. Only
after publication succeeds does it skip the four modeled legacy mutators. Later `PatchROM()`
compatibility scaffolding still runs. One shared exact manifest also binds each ROM to the size and
hash of its ROM-contained Trampoline; an explicit `NS_M18_ASSET` cannot cross-pair families.

The one `COMMITTED` line records the plan/write/publication counts, `legacy-mutators=skipped`, the
admitted identity, and all eight values. Each `newworld-e2e*` profile requires its exact family
record before SYSV, Finder, and authentic-shutdown evidence. A `REFUSED` line means no successful
sealed publication occurred and startup aborts. Unknown NewWorld identities refuse before ROM
mutation or guest launch when the default-on Trampoline frontier is active. Paravirtual/OldWorld
retain their existing path.

## ROM patching diagnostics (`[ROMPATCH]`)

Two env vars control ROM-patch logging at startup (`rom_patches.cpp`). Both are permanent
ROM-porting infrastructure -- use them when bringing up a new ROM version.

**`NS_ROM_LENIENT=1`** — force lenient patch mode for any NewWorld ROM. When a
`find_rom_data` pattern is absent, the patch function logs and continues instead of
aborting. Only effective on `ROMTYPE_NEWWORLD`. `NS_ROM_LENIENT=0` **does** turn it off
(fixed 2026-07-30; it used to be a presence-only `getenv`, so the documented opt-out
silently did nothing). Auto-enabled by checksum for the 9.0.4 G4 ROM; opt out of
auto-detection with `NS_ROM_NO_904=1`.

Exact ROM families admitted by the sealed compatibility manifest automatically use the same
bounded relocated-pattern search because their reviewed production plan requires it. That is
identity-scoped machine policy, not this environment override. `NS_ROM_LENIENT` remains the broad
porting tool for an unadmitted NewWorld ROM.

⚠ **This is a ROM-PORTING diagnostic; it is not safe as a default.** Suppressing patch
aborts hides patches that genuinely failed to land, and the guest then runs with a
half-patched ROM. MEASURED ([#481](https://github.com/khawkins98/NewSheep/issues/481)): with it on, the Mac OS 8.6 boot branched to `PC=0` and
died; with it off, the same disk and ROM reach the Finder desktop in ~12 s. `ss-slot-boot.sh`
used to preset it for **every** boot, and a profile had no way to refuse — both fixed.
If a boot fails in a way that smells like a bad patch, check whether lenient mode is on
before suspecting the guest.

**`NS_ROM_PATCH_TRACE=1`** — log every `find_rom_data` call (hit, relocated, or miss).
Independent of lenient mode; useful on any ROM to see where patterns land.

### Log line formats

| Line | Gate | Meaning |
|------|------|---------|
| `[ROMPATCH] find_rom_data [...] -> HIT @offset` | `NS_ROM_PATCH_TRACE` | Pattern found in declared range |
| `[ROMPATCH] find_rom_data [...] -> RELOCATED @offset (904 whole-image fallback)` | `NS_ROM_PATCH_TRACE` + lenient | Pattern absent in declared range, found elsewhere via whole-image scan |
| `[ROMPATCH] find_rom_data [...] -> MISS (absent even whole-image)` | `NS_ROM_PATCH_TRACE` + lenient | Pattern not present anywhere |
| `[ROMPATCH] find_rom_data [...] -> MISS (abort point)` | `NS_ROM_PATCH_TRACE`, no lenient | Pattern not found -- `PatchROM` will abort |
| `[ROMPATCH] SKIP <name> (absent in parcels)` | lenient mode (always, no trace needed) | Patch site skipped; the named shim is not applied |
| `[ROMPATCH] parcels: <detail>` | lenient mode | Structural skip/info for nanokernel-boot patches |

### Workflow: mapping a new ROM

1. Run with both env vars through an explicit prefs template:
   `SheepShaver/tools/ss-slot-boot.sh --prefs <new-rom.prefs> --label rom-patch --env 'NS_ROM_LENIENT=1 NS_ROM_PATCH_TRACE=1'`.
   Inspect the printed `LOG=` path; do not redirect multiple runs onto one shared `/tmp` log.
2. Grep the log for `MISS` and `SKIP` lines -- these are the patches that need porting.
3. Cross-reference each name against the shim inventory
   (`docs/archive/2026-06/planning/PATCH-68K-SHIM-INVENTORY.md`) to find its concept, EMUL_OP, and search range.
4. For `RELOCATED` hits, verify the patch's offset arithmetic is still correct at the new
   site (the pattern matched, but surrounding code may have shifted).

### Exact pinned-ROM production/private parity (`[ROM-COMPAT-PARITY]`)

`NS_ROM_COMPAT_PARITY=/absolute/path/to/container` enables [#391](https://github.com/khawkins98/NewSheep/issues/391)'s startup-only legacy parity oracle.
It independently re-decodes the named complete container, requires it to match the live source,
builds and applies the sealed 87-site plan to a private image, runs the four production mutators
modeled by that plan, and compares every byte of their 4 MiB outputs plus the eight non-ROM runtime
values those functions publish. Exact equality emits
`ARMED`, `PASS`, and `diagnostic complete`, then exits 0 before guest execution. Refusal or
mismatch emits no positive completion marker (`REJECT` exit 5, `FAIL` exit 3, or
`INCONCLUSIVE` exit 4). Every terminal path first emits `CONFIG-FP` and removes its RPC artifacts.

Prefer the complete gate, which copies the configured asset once into a private snapshot, verifies
that snapshot's pinned SHA-256, uses the same immutable path for both production and private
inputs, and also runs a live fail-closed control:

```sh
make test-rom-patch-parity
```

This diagnostic deliberately disables the normal pinned cutover so the four retained legacy
mutators remain an independent regression oracle. It is not a whole-`PatchROM()` or boot verdict,
does not publish the private image, and does not widen the ROM identity guard. It needs the pinned
ROM asset and a logged-in macOS GUI session and is therefore excluded from `test-all-offline`.
Both arms require the slot wrapper's durable
`TIMED_OUT=0`, one exact canonical `CONFIG-FP`, and one ordered, exclusive verdict sequence.

## Other live diagnostics (pre-existing, ppc-cpu.cpp)

| Output | Trigger | Notes |
|---|---|---|
| `[JIT] diagnostic log: <path>` | first heartbeat | per-instance file; `/tmp/jit_diag.log` symlinks to latest run |
| `[JIT Ns] HOT-PC ...` | same sampled PC 3+ heartbeats | **sampling hint only** — see retraction note above |
| `[JIT Ns] STALL: comp=...` | `NS_JIT_RING_DUMP_ON_STALL=<n>` | one-shot trace-ring dump on compile freeze |
| `[JIT Ns] interrupt delivered` | `NS_JIT_INTERRUPT_LOG=1` | exact per-interrupt PC stream in the diag file; default-OFF because ordinary NewWorld boots deliver thousands |
| `[MACHINE] WARNING: NS_NW_TRAMPOLINE is deprecated ...` | nonzero `NS_NW_TRAMPOLINE` compatibility alias | selects the `newworld` profile after neither `NS_MACHINE` nor the `machine` preference supplies a recognized profile; recognized values win, while unrecognized inputs warn and fall through. Shipping source emits no `[NW-MIRROR]` marker. |
| `[WATCH] pc=... addr=... value=...` | `NS_JIT_WATCH_ADDR` on each detected change | watchpoint hit — see env var entry above for full format |
| `[WATCH-SAMPLE addr=... value=... obs=N ...]` | `NS_JIT_WATCH_ADDR` at logarithmic record counts | edge-independent value sample per watched word (1, 10, 100, … records) — NOT a change report |

### Diagnostic-log retention

Without `NS_JIT_DIAG_LOG`, each run that reaches the heartbeat creates
`/tmp/jit_diag.<YYYYMMDD-HHMMSS>.<pid>.log`. The `/tmp/jit_diag.log` name is only a symlink to
the latest run; it is not another retained capture. Per-instance logs are deliberately not
auto-pruned: older runs are often the only before/after evidence for a boot or performance
regression, and deleting them when a new emulator starts would silently destroy that evidence.

Review captures older than 14 days before removing anything. The filename filter deliberately
excludes the latest-run symlink and unrelated files:

```sh
find /tmp -maxdepth 1 -type f -name 'jit_diag.*.*.log' -mtime +14 -print
```

After reviewing the printed paths and preserving any evidence still needed, repeat the exact
selection with deletion enabled:

```sh
find /tmp -maxdepth 1 -type f -name 'jit_diag.*.*.log' -mtime +14 -delete
```

For evidence that must outlive temporary-directory cleanup, set an explicit durable path, for
example `NS_JIT_DIAG_LOG="$PWD/evidence/jit_diag.before.log"`. An override is used verbatim and
does not create or repoint `/tmp/jit_diag.log`; choose a unique path for concurrent runs.

## Boot-stall watchdog (`[ALARM]` / `[STALL]`)

Catches **early-boot dead-ends that emit nothing else** — the ROM "This startup disk will
not work on this Macintosh model" alert, an early hang, a sad Mac. The trap these fall into:
every higher-level boot signal (`[BOOT]`/`[APP]` modal, `[SYSV]`, `[READY]`) rides the
`SynchIdleTime` idle hook, which only fires once the guest reaches Process-Manager idle — a
wedged guest never does. So the log shows a ~0.2s burst of `[JIT … first compile …]` lines
and then goes silent, and the operator is left staring at a GUI screen the log can't see.

The watchdog (`ns_boot_stall_check`, emul_op.cpp, driven by the host-side heartbeat which
keeps ticking through the wedge) fires on the **shape** of the failure, which is
signal-independent: blocks keep executing fast (~150M/s, a tight already-compiled wait loop)
while **no new blocks compile** and idle is **never reached**.

| Output | Meaning |
|---|---|
| `[ALARM] boot stalled at Ns: no new blocks for Ns, guest NOT idle, still spinning NM/s -> dead-end …` | one-shot when the stall is confirmed (default ~15s). Names the front dialog if the WindowManager is up (later prompts: disk-repair, rebuild-desktop); for a **pre-System DSAlert** (e.g. the model-rejection screen) WindowList reads `0xffffffff` — it says so and points you to a screenshot. |
| `[STALL] still wedged at Ns …` | re-stated every 30s after the alarm, so a `tail` of the log shows the live stalled state instead of silence. |
| `[RECOVERED] boot reached idle at Ns …` | one-shot retraction — printed if an `[ALARM]` fired but the guest *then* reached idle (a slow medium that crossed the threshold yet did boot). Makes a false alarm self-correcting; if you see it, raise `NS_BOOT_STALL_SECS`. |

**Why this is NOT the forbidden "same-PC" rule** (warning-matrix retraction above): that
caution is about POST-boot HOT-PC sampling. This watchdog is scoped strictly **pre-idle** and
self-disarms the instant `[BOOT] idle` fires (healthy boot ~10s « 15s threshold), and re-arms
if compilation resumes — so a healthy boot never trips it. Tunable via `NS_BOOT_STALL_SECS`
(default 15; `0` disables). Empirically verified: `[ALARM]` at 15.0s on the failing 9.2.1
NewWorld boot (2026-06-07).

## ⚠️ Which engine runs your code — probe blindness (read before trusting a silent probe)

> **★ This table is DERIVED FROM SOURCE and mutation-tested as of 2026-09-03.** It was PROSE,
> and prose was wrong: it listed `NS_M18_REACH` as a flat post-publish survivor, which
> retroactively voided every 68k reach measurement taken across `[NW-VM-SHADOW] INSTALLED`.
> Each instrument DECLARES its hosting in `SheepShaver/tools/diagnostics/lane-visibility.json`, and
> **`python3 SheepShaver/tools/diagnostics/lane-visibility-audit.py`** computes the truth from
> `ppc-cpu.cpp` and exits 1 on drift. Run it before quoting a silence; `--emit` regenerates
> the table below; `--show NAME` dumps everything derived about one symbol.
>
> **What v2 DERIVES (2026-09-03 rewrite).** v1 *trusted* the `hosted_by` field and stayed green
> through two wrong rows in one night (`ns_systraj_record` named the wrong host;
> `r24stream_emit` was undeclared and the name-prefix discovery predicate could not see it).
> v2 trusts nothing: it resolves each instrument's REAL enclosing functions transitively from
> the source, so **`hosted_by` is now a checked assertion, not an input**; it derives
> `block_observers_gated` from lexical containment in an `if` reading
> `ns_m18_block_observers_armed()` (direct or via a local `bool` alias — other
> `__builtin_expect(pred,false)` guards are NOT the bank); it records **per call site**, because
> `r24stream_emit` has one gated `legacy-jit` site inside `r24ring_record()` and one ungated
> `interp` site and no single boolean can say that; and it FAILS on an instrument-shaped symbol
> that is in none of `instruments` / `not_instruments` / `unreviewed`.
> `SheepShaver/tools/tests/lane-visibility-audit-test.py` is the mutation harness: it re-seeds both
> historical errors and 15 more, and classifies each as KILLED / SURVIVED / STRUCTURAL / BROKEN
> — a mutation that merely breaks the script is not a caught error.
>
> **The three buckets in the manifest.** `instruments` = derived and checked. `not_instruments`
> = a REASONED opt-out; every entry carries a sentence and a stale entry fails the audit.
> `unreviewed` = symbols the discovery predicate flags that nobody has lane-audited — **a
> reading from one of those is NOT lane-checked**; the audit prints the count every run
> (`--triage` lists them).
>
> **What it still cannot tell you — printed on every run, not buried here:** that an instrument
> is semantically right, that its env gate is armed, or that a lane is reached at runtime (a
> positive control's job — `SheepShaver/src/include/ns_instrument_guard.h`). And it sees no call
> made through a function pointer, virtual dispatch, or a macro, ANYWHERE: an empty result is
> not proof that no such call exists. Rows it could not fully resolve are listed as UNVERIFIED
> on every run and must carry an `unverified` reason in the manifest.
> listed `NS_M18_REACH` as a flat post-publish survivor, which retroactively voided every 68k
> reach measurement taken across `[NW-VM-SHADOW] INSTALLED`. Each instrument now DECLARES its
> hosting lanes in `SheepShaver/tools/diagnostics/lane-visibility.json`, and
> **`python3 SheepShaver/tools/diagnostics/lane-visibility-audit.py`** derives the truth from where the call
> sites actually are in `powerpc_cpu::execute()` and exits 1 on drift. Run it before quoting a
> silence; run `--emit` to regenerate the per-instrument table below. It also knows about
> `hosted_by` (an instrument with no direct call site, e.g. `NS_M18_SYSTRAJ` inside
> `probe68k_state()`) and per-lane preconditions (`NS_M18_REACH`'s interp-lane site sits inside
> `if (other_scope)` — armed only by `NS_M18_VM_POSTPUBLISH_RECEIPT`).
>
> **What it cannot tell you:** that an instrument is semantically right, that its env gate is
> armed, or that a lane is reached at runtime. That is a positive control's job — see
> `SheepShaver/src/include/ns_instrument_guard.h`, whose `Control` prints
> `VOID: positive control ... never fired` *instead of* a number. `[PROGRESS hwm]` and `[REACH]`
> are the retrofitted worked examples: both now state their own control and lane scope at exit.

### `[DUMP-REGISTRY]` — the exit-dump census (2026-09-04)

Controlled `[GUEST-DATA-MMU] FATAL` exits that call `ns_fatal_exit_dumps()` rescue
explicit `NS_EXIT_DUMP` / `NSExitDumpRegisterNamed` diagnostics before `abort()` and
before guest memory release ([#2312](https://github.com/khawkins98/NewSheep/issues/2312)). This includes late registrations and does not
require `NS_FATAL_EXIT_DUMPS=1`; that flag still selects the additional fixed reports.
The registry names each callback before invoking it and prints `fatal rescue done`.
Reentry and duplicate registrations do not repeat callbacks, and registered fixed
reports are not printed twice. Bare `atexit`, `NoRescue`, foreign-image callbacks and
SDL teardown are excluded. Normal exits still use libc's unchanged LIFO chain.
This contract covers these controlled CPU-thread abort sites only: it does not
establish arbitrary fatal, concurrent term-drain or async-signal safety. Unregistered
reports outside the fixed list remain UNPRINTED, not zero.

The bounded `ns_trace_buffer` registers one explicitly named drain on first use.
Controlled CPU-fatal dispatch therefore flushes already-copied trace lines before
`abort()`. Normal/term exits use the same callback; an inactive or manually drained
ring emits nothing automatically. Standalone ring builds retain their libc atexit
fallback without a mandatory registry link. This does not rescue arbitrary signals
or direct aborts, and does not change bare-atexit eligibility. Trace append paths
still avoid per-event stderr writes (the existing opt-in drain-on-fill mode retains
its per-window output policy).

> ⚠ **An `emul_thread_fatal` crash also prints no exit reports.** On this SIGSEGV path the tick
> thread prints registers, runs only `ns_m18_zone_dump_now()`, and returns `NULL`
> (`main_unix.cpp:19490-19530`); it does not call `exit()`, so no `atexit` handler, including
> `[DUMP-REGISTRY]`, runs. The zone dump is an instrument-specific rescue, not a registry flush.
> Every other exit-time instrument is **UNPRINTED, not zero** on this path. No general crash-safe
> flush exists: do not infer that a registered handler is safe to call there.

> **The exit path used to manufacture zeros.** `main_unix.cpp`'s `[DUMP-DONE]` atexit handler
> calls `_exit()` on the `NS_TERM_DUMP` drain path and on any exit reached off the main thread,
> because `SDL_Quit`'s Cocoa teardown is main-thread-only and traps elsewhere ([#481](https://github.com/khawkins98/NewSheep/issues/481)). `atexit`
> is LIFO, so that `_exit()` **discarded every handler registered earlier than `[DUMP-DONE]`** —
> i.e. everything registered before `ns_register_late_atexit_dumps()`, which `main()` calls right
> after `init_sdl()`. A handler registered at **static-init time** is registered earliest of all,
> therefore runs last, therefore was **guaranteed** to be skipped on every diagnostic boot.
> Its absent output was indistinguishable from a measured zero — the failure shape the zero rule
> above exists to stop, generated for free at the exit path.

**What it cost, measured.** On a 40 s `--profile heavy-finder` drain boot, the pre-fix binary
emitted **no `[ARM] NS_M18_DWELL_WORK` receipt at all** — the `ns_instrument_guard.h` Arming
contract says a registered instrument with no receipt makes the run *unusable as evidence about
it*, and that receipt was structurally unreachable on every drain boot. The `[CURSOR-*]` exit
summary (`CURSOR-GATE`/`CURSOR-DEV`/`CURSOR-RECT`/`WINDOWLIST-VIEW`/`CURSOR-VBL`/`CURSOR-BUSY`)
was lost the same way; it survived only because that probe was patched to also print inline on a
slow cadence after its first run lost its entire summary.

**The fix is interposition, not discipline.** `SheepShaver/src/machine/ns_exit_dumps.cpp` defines
`atexit`, so every registration from the emulator's own objects is recorded in an ordered table
and then forwarded to libc (normal exits are unchanged). `NSExitDumpBarrier()` marks the index at
which `[DUMP-DONE]` is registered; on the bypass path `NSExitDumpRunPreBarrier()` runs the
pre-barrier set by hand, naming each handler *before* it runs it, and `NSExitDumpCensus()` prints
the counts. Contract and rationale: `SheepShaver/src/include/ns_exit_dumps.h`.

**What is deliberately still skipped.** `SDL_Quit` lives in the SDL dylib, and the rescue only
runs handlers whose code is inside the emulator image — so the one teardown the bypass must keep
skipping is excluded *structurally*, not by an allowlist. It is still **named** in the receipt as
`held`, so the skip is on the record.

**Reading the receipt** (stderr, unconditional on an `atexit` path that reaches `[DUMP-DONE]`):

```
[DUMP-REGISTRY] pre-barrier rescue: why=term-drain pending=2 held=1 of 3 below barrier ...
[DUMP-REGISTRY] rescue #2 ns_m18_cursor_lowmem_report
[DUMP-REGISTRY] held   #1 SDL_Quit reason=main-thread-only Cocoa teardown (#481) (NOT run: ...)
[DUMP-REGISTRY] rescue #0 dw_atexit
[DUMP-REGISTRY] pre-barrier rescue done: ran=2 held=1
[DUMP-REGISTRY] NOT-REGISTERED exact_printer_name
[DUMP-REGISTRY] census tag=term-drain intercepted=24 barrier=3 pre_barrier=3 post_barrier=21 \
                rescued=2 no_rescue=1 overflow=0 expected=1 not_registered=1 \
                expect_overflow=0 forward=ok
```

| Field | Meaning | Bad value |
|---|---|---|
| `intercepted` | atexit registrations from our own objects | — |
| `barrier=UNSET` | `ns_register_late_atexit_dumps()` never ran (exit before `init_sdl`) | loud; nothing was rescued |
| `pre_barrier` | handlers `_exit()` would have discarded | — |
| `rescued` | of those, how many the bypass ran by hand | — |
| `no_rescue` | held on purpose; each is named on its own line | — |
| `overflow` | registrations the table could not track | **any non-zero** — raise `NS_EXIT_DUMP_MAX` |
| `expected` | explicit owner-declared exact printer identities | — |
| `not_registered` | expected name/function pairs without a pre-barrier exact registration; each gets a `NOT-REGISTERED` row | **any non-zero** — those counters are UNPRINTED, not zero; `UNMEASURED` if either table overflowed |
| `expect_overflow` | expectations the fixed table could not track | **any non-zero** — raise `NS_EXIT_DUMP_EXPECT_MAX` |
| `forward` | `MISSING` = `dlsym(RTLD_NEXT,"atexit")` failed | **`MISSING`** — normal exits lose dumps |

**The absence of the `[DUMP-REGISTRY] census` line is itself a reading**, and a different one
from a zero: `intercepted=0` means nothing was registered; *no census line* means the registry
never ran **or the process took a non-`atexit` path** (including `abort()` and
`emul_thread_fatal`). Do not read one as the other.

**Registering a new end-of-run dump.** Use `NS_EXIT_DUMP(fn)` from
`SheepShaver/src/include/ns_exit_dumps.h` rather than a bare `atexit(fn)` — a bare call is still
intercepted and still rescued, but the receipt then names it via `dladdr` (a mangled or nearest-
symbol *hint*) instead of exactly. Use `NSExitDumpRegisterNoRescue(name, why, fn)` for a handler
that must be censused but never run on the bypass path. Unit test:
`SheepShaver/src/machine/test_ns_exit_dumps.cpp` (in `make -C SheepShaver/src/machine check-portable`).

**An exit dump must not be able to fault on guest memory ([#2582](https://github.com/khawkins98/NewSheep/issues/2582), [#2588](https://github.com/khawkins98/NewSheep/issues/2588)).** On a normal Shut Down
the `atexit` handlers run after `Quit()` has released guest RAM, and a link read out of guest data
can point at an unbacked host page; either fault kills every summary after it. A dump that follows
a pointer read from guest memory reads through a refusing reader: `ns_m18_diag_read32()` or
`ns_m18_bootstate_read32()` in `ppc-cpu.cpp`, or `ns_diag_guest_readable()`
(`ns_diag_guest_span.h`) beside `ReadMacInt*`. A refusal prints a line containing `UNMEASURED`
and `(#2588)` or `(#2582)`, and a `0xffffffff` in that dump is the refusal sentinel, not guest data.
`SheepShaver/tools/tests/test_exit_dump_guest_reads.py` lists every exit dump that still reaches a raw
guest read, with its class and guard; a new one fails that test until it is classified.

An owner that can prove, outside its measured lane, that an exact printer must later be registered
may call `NS_EXIT_DUMP_EXPECT(fn)` first. Both the expectation and exact registration must happen
before `NSExitDumpBarrier()`: the census reads that immutable pre-barrier prefix, so an event-driven
or post-barrier registration cannot certify an absence verdict. The census then prints
`[DUMP-REGISTRY] NOT-REGISTERED fn` if no exact `NS_EXIT_DUMP(fn)` or
`NSExitDumpRegisterNamed()` registration of that same callback followed. This is intentionally
opt-in: it does **not** turn a bare `atexit()` or a `dladdr` symbol hint into an identity contract,
and a printer that only exists after a counted event must not be expected before that event. If
either fixed registry table overflows, per-printer absence is `UNMEASURED`, never guessed.

`NS_PML_VERIFY_IDENTITY` is one reviewed production enrolment: the SDL Unix launch declares and
registers the exact `ns_vm_verify_standalone_atexit` receipt before the barrier, independently of
whether an IDENTITY access is later reached. On a normal `atexit` path, read
`[VM-CENSUS VERIFY] NOT ARMED ...` as the measured lane's refusal, not as zero accesses. This does not cover `abort()`,
`emul_thread_fatal`, or any other path that never reaches the registry census.

`NS_M18_CURSOR_LOWMEM_TRACE` is the second: its SDL-init gate declares and registers the exact
`ns_m18_cursor_lowmem_report` pair before the barrier, independently of later ADB sampling. The
report refuses with `NO VALID SAMPLES ... no conclusion can be drawn`; a `FROZEN` report still
requires its independent host-motion delivery witness. Normal Quit emits its snapshot before
teardown, while early/term-drain exits retain the `atexit` fallback; only the registry/census
receipt is absent on a non-`atexit` path.

This is the bounded [#1605](https://github.com/khawkins98/NewSheep/issues/1605) closeout: it establishes the exact contract and these two source-reviewed
enrolments, not a bulk identity catalogue or a crash-path flush. Later owners must separately prove
their gate and no-event semantics before adding an expectation.

Registry/rescue receipts certify emission, not CPU quiescence. `NS_TERM_DUMP`
runs exit handlers on the drain thread while the CPU may still execute. Mutable
CPU-owned data requires a safe-point immutable snapshot with release/acquire
acknowledgment; timeout must report UNMEASURED, never fall back to live reads.
A stdio lock prevents interleaved lines but does not synchronize the observed data.

### The zero rule, and the DOMAIN declaration (2026-09-03)

> **This campaign's most-wanted result and its instruments' commonest failure are the same
> output: a zero.** "X never happened" is what every lane hopes to prove, and it is exactly what
> a blind, unarmed, mis-thresholded or out-of-domain instrument prints for free. **A non-zero
> reading carries its own proof of liveness. A zero carries none.**
>
> **The rule, now structural:** a diagnostic that can report zero must, in the same run and the
> same arm, report a **liveness witness** — a quantity that is non-zero whenever the instrument
> could have seen anything — and when that witness is zero it prints **`NON-MEASUREMENT`**,
> never `0`.
>
> `ns_instrument_guard.h` enforces it with **`Measure`**, which deliberately exposes **no
> integer accessor for its count**: `fprintf(f, "%llu", m.hits())` does not compile, so a bare
> number cannot be emitted without the witness that qualifies it. (`is_measurement()` returns a
> bool; `witness_count()` returns the witness, which is self-proving.) Two further guards land
> the other two liveness shapes: **`Bipartition`** reports `DEGENERATE THRESHOLD` when 100% of
> observations fall on one side — the `NS_M18_FRAME_WATCH_TOP=64` failure, where the threshold
> sat *below* the watched routine's own ~490-byte frame and the FOREGROUND count printed a
> structural zero — and prints the observed range so a valid threshold can be picked; and
> **`Arming`** supplies receipt formatting when its owner calls `emit()` or explicitly calls
> `emit_receipts()`: `ARMED` / `NOT-REQUESTED` / `UNARMABLE(reason)`, or **`NO RECEIPT`** for
> unresolved arming. **Registration alone emits nothing; no global exit sweep is installed.**
> Owners must register a reporting callback reachable independently of the measured lane.
> For example, `i1366_receipts_register()` installs an explicit exit report whose `.emit()`
> calls expose the VM-off lane's unresolved arming. A lazily constructed instrument whose
> accessor never runs is not registered and cannot appear in any sweep. The optional
> `emit_receipts()` return value counts unusable registrations, but no automatic run gate
> consumes it. For an enforceable, explicitly named owner set, use the slot wrapper's
> [`--require-arming` contract](../tools/README-slots.md#required-instrument-receipts):
> missing or unusable receipts block success, including a lazy owner never created.
> This does not discover every owner or prove observation liveness/final shutdown.
> Silence outside that explicit set is still not success.
>
> **⛔ Three of the six failures are NOT liveness failures and no witness catches them.** The
> instrument was alive, armed and counting something real — just not the thing its consumers
> believed:
>
> | # | Failure | Class |
> |---|---|---|
> | 2 | `r24` presents the DR's **extension word**, so an `r24` value at an instruction's last word was read as entry to what that instruction calls | unit / convention |
> | 5 | `NS_PROBE_PC` counts **dispatched block entries** — chaining *and* fall-through skip it — so it reads 0 on an address whose enclosing function returns 62,813 times (`[PROBE-SUM]` does not fix this) | granularity |
> | 7 | A QEMU write-probe verified its read-back on a **different physical page** for the same VA, producing a false POSITIVE | address domain |
>
> So the rule is not "zeros lie, non-zeros are safe": a **write** instrument's domain includes
> *which physical page a VA maps to at the moment it touches it*.
>
> **The countermeasure is a `domain` block per instrument** in
> `SheepShaver/tools/diagnostics/lane-visibility.json` (manifest schema 3), with two derived-and-checked
> fields and two prose fields that are printed as UNDERIVED on every run:
>
> | field | checked how |
> |---|---|
> | `granularity` | **DERIVED** from the lanes of the call sites and compared. A site in a JIT block-entry bank observes a `jit-block-entry`; `interp` sites observe an `interpreted-instruction`. An instrument whose only sites are block-entry banks structurally **cannot declare** that it counts instruction executions or function entries — that is trap 5, stated once. |
> | `arming.env` | **DERIVED**: each declared gate must be passed to some function in `ppc-cpu.cpp`, seen through a *comments-stripped, strings-kept* view. A gate that exists only in a comment, or was renamed in code, fails as **UNARMABLE** — the `MachineFrontierGate` shape, where a default-off gate was silently unarmable and three boots were reported "armed and inert". (This check bit immediately: `[PROGRESS hwm]`'s gate is `NS_M18_PROGRESS_HWM`, not `NS_PROGRESS_HWM`.) |
> | `counts` | prose: what **one increment** means. Not derivable — printed as UNDERIVED every run. |
> | `arming.precondition` | prose: what must **already have happened** for it to arm. Not derivable, but printing it is what makes trap 6 visible: the `'flmp'` observer's precondition was the guest's *first Finder idle*, strictly downstream of the park it existed to measure, so it could never arm on the arm that mattered. |
>
> An instrument with no `domain` must be named in **`domain_deferred`** — an acknowledged
> backlog that can only shrink (a stale name, or one that has since grown a domain, fails).
> The audit prints `DOMAIN declared N/37; DEFERRED M` on every run.
>
> **Both guards are mutation-tested, and a green result means nothing until they have been shown
> to go red:**
>
> ```bash
> python3 SheepShaver/tools/diagnostics/instrument-guard-mutation.py     # 11 cases, NOCOMPILE/KILLED/SURVIVED/BROKEN
> python3 SheepShaver/tools/tests/lane-visibility-audit-test.py    # 25 cases, KILLED/SURVIVED/STRUCTURAL/BROKEN
> ```
>
> Each builds into a **fresh temp directory** — a mutation harness that does not force a rebuild
> reports stale-binary noise that looks exactly like a test gap. `EXPECT_SURVIVE` cases are
> **documented limits**, not pass marks. The standing one: the guard **cannot verify that the
> witness is independent of the count**. Making `hit()` also bump the witness survives every
> test, and would make a genuinely-live instrument that saw nothing unable to say so.
> Independence is a review obligation.

### Per-instrument lane visibility (derived — regenerate with `lane-visibility-audit.py --emit`)

`legacy-jit` = the two aarch64-JIT block-entry seams (stops compiling at the VM publish) ·
`decode-cache` = `PPC_DECODE_CACHE` (NK cold-init) · `postpublish-ijit` = `do_instruction_jit`
(every non-arena PC once `ns_m18_vm_shadow_active_flag != 0`) · `interp` = `do_interpret`
(post-publish this serves the DR arena). An instrument in NEITHER of the last two is blind
after the publish. `block_observers` gated = also silent whenever
`ns_m18_block_observers_armed()` is false.

| Instrument | Hosting lanes | via | `block_observers` gated | Blind after VM publish? | Derivation |
|---|---|---|---|---|---|
| `a7trace_record` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `dtrace_block_entry_check` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `dtrace_probe_instr` | `decode-cache`, `interp` | - | no | no | derived |
| `hb_tick` | `decode-cache`, `legacy-jit` | - | no | **YES -- blind** | derived |
| `iring_jit_block` | `legacy-jit` | - | no | **YES -- blind** | derived |
| `iring_record` | `decode-cache` | - | no | **YES -- blind** | derived |
| `ns_bootstate_poll` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_fe06_symmetric_poll` | `decode-cache`, `interp`, `legacy-jit` | - | no | no | derived |
| `ns_m18_accl_identity_check` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_m18_atrap_hist_check` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_m18_cfm_resolve_log` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_m18_driver_install_census` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_m18_excentry` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_m18_gsl_census` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_m18_mpp_consumer_trace` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_m18_ndrv_walk_trace` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_m18_nr_dump` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_m18_nulltarget` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_m18_vm_postpublish_receipt_entry` | `interp`, `postpublish-ijit` | - | no | no | derived |
| `ns_m18_wildtrap` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `ns_progress_hwm_record` | `legacy-jit` | - | no | **YES -- blind** | derived |
| `ns_systraj_record` | `legacy-jit` | `probe68k_check` | no | **YES -- blind** | derived |
| `probe68k_check` | `legacy-jit` | - | no | **YES -- blind** | derived |
| `probe68k_state` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `r24ring_record` | `legacy-jit` | - | yes | **YES -- blind** | derived |
| `r24stream_emit` | `interp`, `legacy-jit` | `r24ring_record` | mixed | no | derived |
| `reach_latch_record` | `interp`, `legacy-jit` | - | mixed | **only if other_scope** | derived |
| `snap68k_check` | `interp`, `legacy-jit` | - | mixed | **only if other_scope** | derived |
| `store_tracedb_observe` | `decode-cache`, `interp` | - | no | no | derived |
| `t68k_trace` | `legacy-jit` | - | yes | **YES -- blind** | derived |


Guest code runs in **five** distinct execution paths, and most probes hook only ONE.
⚠ **Two of the five open only AFTER the VM shadow publishes** — see the post-publish rows below.
That gap produced three false conclusions in a single session (2026-09-02, [#1151](https://github.com/khawkins98/NewSheep/issues/1151)), including a
formally-withdrawn ledger REOPEN. If your measurement spans `[NW-VM-SHADOW] INSTALLED`, read those
rows FIRST.
A probe that "returns nothing" usually means *your code runs in an engine the probe can't
see* — NOT that the code didn't execute. (This cost several wasted probes in the 2026-06-17
NK cold-init investigation before it was understood.)

> **⚠ There is a SECOND, independent "which engine" axis, on the GUEST side.** The five
> paths below are **our host** execution lanes for PowerPC. Orthogonally, the **Mac ROM
> itself carries two 68k engines** — an interpreter (`0x5036ea00`, dispatch table
> `0x50380000 + opcode16 * 8`) and a dynamic recompiler (`0x503782a8`, `0x50370000`–
> `0x50378xxx`) that runs translated 68k out of a **RAM code cache**, cache-to-cache, never
> re-entering ROM once a call site is linked. So being at a 68k address in the arena does
> **not** establish which 68k engine owns execution, and a fixed-ROM 68k hook is
> structurally blind to a live recompiler. Which one is armed on a given boot is a
> measurement (the [#1088](https://github.com/khawkins98/NewSheep/issues/1088) calibration found the interpreter only). See the
> `NS_PROBE_68K` entry's tool-selection rule below and
> [`docs/planning/newsheep/2026-08-22-1086-two-68k-engines.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-22-1086-two-68k-engines.md).

| Engine | Where | What sees it | What's BLIND to it |
|---|---|---|---|
| **aarch64 JIT** | hot RAM/ROM blocks (`ppc-jit.cpp`) | `NS_PROBE_PC` (block-**entry** only — *not* mid-block PCs), `NS_SEED_MEM` PC-triggered, the trace ring | the `do_interpret` loop hooks |
| **`do_interpret` loop** | fallback per-insn interp (`ppc-cpu.cpp`) | a hook in that loop | `NS_PROBE_PC` |
| **`PPC_DECODE_CACHE`** | the relocated NK / cold-init (`ppc-cpu.cpp` ~`bi->di[k].execute()`) | a hook in the **decode-cache block loop** | **BOTH** `NS_PROBE_PC` *and* the `do_interpret` hook |
| **`do_instruction_jit`** (POST-PUBLISH) | every **non-arena** PPC PC once `ns_m18_vm_shadow_active_flag != 0` (`ppc-cpu.cpp:32866-33075`) | `NS_M18_VM_POSTPUBLISH_RECEIPT`, `NS_M18_VM_RETURN_LEDGER`, `NS_GUEST_INSTRUCTION_A64_TRACE_PCS`, the POST-MR join, `[GUEST-IJIT]` | `NS_PROBE_PC`, `NS_M18_DECODE_TRACE`, `NS_JIT_PROFILE`, `t68k_trace`, `ns_progress_hwm_record`, `ns_systraj_record`, `hb_tick` |
| **uncached arena `do_interpret`** (POST-PUBLISH) | every **arena** PC (`0x68000000-0x68100000`) once the shadow flag is set | `ns_fe06_symmetric_poll`, `snap68k_check`, `reach_latch_record` (so `NS_M18_REACH` works **only when `NS_M18_VM_POSTPUBLISH_RECEIPT` is armed** — that interp-lane site sits inside `if (other_scope)`; unarmed, REACH is blind post-publish and a MISS covers only the pre-publish window), the receipt's arena feed | `NS_PROBE_PC`, `t68k_trace`, `ns_progress_hwm_record`, `NS_M18_TRACE_68K_PC`, `NS_PROBE_68K[_ALLBANDS]`, `hb_tick` |

Ledger disposition: `ledger-history:1151-SWALLOWED-OPCODES`.

**Rules of thumb:** (1) `NS_PROBE_PC` fires at JIT **block entry** — a mid-block PC (e.g. an
NK cold-init instruction) will never trigger it, even if that block runs. (2) The NK
cold-init at `0x00f1xxxx` runs through `PPC_DECODE_CACHE`; the steady-state NK runs
JIT-compiled+chained — so `NS_PROBE_PC` and a `do_interpret` hook are silent for *both*.
(3) **Prove your hook is live**: include a PC you KNOW executes (DEC handler / steady-state
spin) and confirm it emits. That proves only the named observer lane is live, not that a silent target is absent. (4) Do NOT use
`NS_JIT_INTERP_RANGE` to "force interp so my hook fires" — forcing a large range to interp
DEGRADES the boot (it can die before reaching your target), so the silence is a confound.
(6) **AFTER `[NW-VM-SHADOW] INSTALLED`, most of this section's advice stops applying.** The publish
sets `ns_m18_vm_shadow_active_flag`, which enables `guest_instruction_jit_live_route_enabled()`
(`guest_instruction_jit_live.cpp:42-52`, `guest_isi_live.cpp:51-68`) and re-routes the dispatcher to the
two post-publish lanes above. **Neither `NS_JIT_NO_CHAIN=1` nor `NS_JIT_BTB_FASTPATH=0` (a switch deleted with its fast path by
[#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4 stage 3b) restored
visibility** — they change legacy compilation, not post-publish routing. Measured proof, one run
(`20260902-123823.72475` / `…-122856.33606`): `[PROBE-SUM] 0x00f18a4c visits=0` while the lane-aware
receipt logs `EDGE seq=1 entry=00f18a4c` — same PC, same run, one instrument blind. Symptoms that are
NOT guest behaviour: a throughput collapse (the uncached interpreter replacing the JIT, ~40x), a
`PROGRESS hwm` that plateaus, and the `[HB]` heartbeat going silent (`hb_tick` is legacy-lane-only).
**Use instead:** `NS_M18_VM_POSTPUBLISH_RECEIPT=1` (edge list; note it keeps the FIRST 64 edges and
reports the rest as `dropped=`), `NS_M18_VM_RETURN_LEDGER=1` (proves handler completion),
`NS_GUEST_INSTRUCTION_A64_TRACE_PCS` (shell env, `;`-separated, span-covering so an interior word is
not a false negative), and `NS_M18_REACH` **only when paired with `NS_M18_VM_POSTPUBLISH_RECEIPT=1`** — unpaired it is blind in the arena lane too (see its row above).
(5) **"Does PC X execute at all?" questions — use `NS_JIT_NO_CHAIN=1`.** Chained blocks
execute without touching the dispatch loop, so even a block-entry probe like `NS_PROBE_PC`
is BLIND to them. Setting `NS_JIT_NO_CHAIN=1` forces every block through the dispatcher,
making every entry observable. The boot still runs JIT-compiled (far faster than
`NS_USE_JIT=0`. On VM-off main that lane never boots at all: about 10 s in, an unbridged
`fe73` EmulOp gives dsLineFErr and the `0x500047ae` SysError spin, [#2336](https://github.com/khawkins98/NewSheep/issues/2336). That, not raw
slowness, is why it "never reached" later stages). **Standard recipe:**
`NS_JIT_NO_CHAIN=1 NS_M18_DECODE_TRACE=0xPC` can improve legacy block-entry
visibility. It does not cover canonical A64 or establish a complete observation interval.
The 2026-06-30 historical `0x500dd560` experiment recorded a zero with anchors after
unchaining; its former global TRUE-negative interpretation is withdrawn by [#1264](https://github.com/khawkins98/NewSheep/issues/1264)'s lane audit.
Use the unit-bearing contract below rather than the old aggregate liveness banner.

> **Companion: `<repo-root>/tools/kdp-layout.py`** — given SDR1/SPRG0/KDP, prints every named KDP/ECB cell's
> absolute address (kills the HTAB-vs-KDP 0x2000 base error: `[KDP-8]` is `(HTAB-0x2000)-8`, not
> `HTAB-8`). And `ss-slot-boot.sh` echoes these tips at launch + rejects `;`-joined `--env`.

> **⚠ THERE ARE TWO `tools/` DIRECTORIES.** Repo-root `tools/` holds the address/layout/disasm
> helpers (`addr.py`, `kdp-layout.py`, `m68k-dis.py`, `ring-walk.py`, `dis68k.py`, `gates.sh`,
> `env_inventory.py`, the doc guards); `SheepShaver/tools/` holds the boot/probe/differential
> toolchain. A bare `tools/`-prefixed path in a doc is AMBIGUOUS, and an agent working from `SheepShaver/`
> resolves it the wrong way — on 2026-09-02 a lane reported four of the repo-root tools as
> "referenced here but missing from the tree" when all four existed, and the archive shows the
> same confusion twice before that. Docs now write a `<repo-root>/tools/...` prefix explicitly, and
> `python3 <repo-root>/tools/check_doc_tool_paths.py` fails on any `tools/` reference that is
> missing, ambiguous, or unqualified. (`jit-poll-weight.py`, referenced by earlier drafts, was
> never committed — read the `[JIT-POLL-WEIGHT]` lines directly.)

### DECODE-TRACE V2 observation contract

[#1264](https://github.com/khawkins98/NewSheep/issues/1264) separates five units: `decode-pre-handler`, `jit-block-leader`,
`jit-block-containment`, `isi-fetch-attempt`, and `vector-fetch-success`. The new
vector seam runs only after the actual raw fetch returns; it retains the saved fetch
PC and fetched opcode on success, and counts attempts/refusals separately. It does
not call the broad decode observer, perform extra guest data reads, or activate
VM/C5/STEP observers. Requested vector memory fields print `UNMEASURED`; CPU register
fields remain sampled. None of these units proves handler completion or retirement.

The maximum 16 targets and three anchors have separate requested/alternate form
counters per unit. `address=` is the observed matching PC for exact units; containment
rows explicitly identify a contained target, not an executed instruction. Sampled
hit lines preserve actual PC and unit. All eight configured fields fit the bounded
1024-byte detail buffer. Vector sampling does not change other lanes' sample cadence.

`BEGIN`/`END` delimit a complete row set, not a complete execution interval. Shutdown
loads counters atomically but separately (`snapshot=noncoherent`); they must not be
subtracted as a coherent census. Missing/malformed/duplicate/version-mismatched
summaries are UNMEASURED. Canonical A64, the raw-arena fallback, host writes and
chained entries that bypass callbacks remain outside coverage. Anchors cannot certify
zeros, and old aggregate receipts lack the units needed to reconstruct them.

`ss-trajdiff.py` accepts positive exact pre-handler/actual block-leader observations
at the actual requested landmark address, with their unit disclosed; it does not
infer an observed PC from an alternate address. Fetch/attempt/containment-only rows
and all V2 zeros stay UNMEASURED. Its JSON and human analysis modes return 2 for
UNDETERMINED. `cfm-contract-gate.sh --log FILE` uses the same strict parser, requires
a positive exact site observation, and disables its historical fallback on replay
because a log alone lacks launch provenance. The store criterion remains a separate
observation, not proof of import causality. See
[`README-trajdiff.md`](../tools/README-trajdiff.md) for consumer compatibility limits.

## Restored narrative — misread guards the record schema has no column for

The W2.2 migration compressed per-instrument prose into a 10-field record. Three pieces of the
pre-migration manual are **live guidance that no field can hold**: each one exists to stop a
specific false conclusion an agent has already drawn at least once. They are restored here
verbatim in substance from
[`docs/archive/2026-09/DIAGNOSTICS-pre-w22.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09/DIAGNOSTICS-pre-w22.md).

Judged the other way and left in the archive, deliberately: the Machine Layer **M3a** (exception
core / DEC delivery / OpenPIC wave-2 / M7 host IRQ / M8 slot-4 / SCC Rx), **M3b** (Cuda + ADB stub,
`[VIA] orb:`, M10 CGRP, the PRAM divergence note, the retirement banners) and **M6a** (Mixed Mode
switch knobs and capture-only telemetry rings) sections, plus the per-knob `#101` CFM / `#201`
`#235` OF-CI investigation history. Those are a wave-by-wave **log of a bring-up** — what was
tried, in what order, with what banner — not instructions for choosing an instrument today. Their
names, source locations and markers survive in the records; their history survives in the archive.

### `NS_DR_R24_RING` — stale r24 during a native excursion is NOT a 68k transfer

**⚠ R24-ring contamination caveat (FINDINGS-i63 UPDATE 5):** while the arena runs native PPC
(MixedMode/native excursion), `r24` holds the **last 68k PC dispatched before the excursion** — it
is stale data, not a live 68k fetch. An `r24`→low-value transition visible in the ring during a
native excursion (writerPPC = `0x500exxxx`) is a **benign stale-r24 artifact, not a real 68k null
transfer**. For faults on the MixedMode/native path use the PPC-pc-aware instruments
(`NS_PROBE_PC`, `NS_M18_DECODE_TRACE`, `NS_M18_EXC_TRAP`); `NS_M18_NULLTARGET` explicitly filters
real 68k fetches (writerPPC inside the arena emulator window `0x68060000..0x6806ffff`) from
stale-r24 native excursions.

`r24` is also the only way to observe 68k control flow at all — 68k PCs are PPC-probe-blind,
because `NS_PROBE_PC` keys on PPC block-entry PCs. For a register-file dump at a 68k PC use
`NS_PROBE_68K`.

### Reading the guest's machine description ([#290](https://github.com/khawkins98/NewSheep/issues/290)) — `[HWINFO]` / `[HWINFO-PUB]`

**Read this before writing another probe against the NanoKernel's InfoRecord.** Five false zeros
were burned on this problem in one day, and the fifth was *the probe address itself*.

`NS_M18_HWINFO_AT=0x...` overrides the default `0x01183000` base if the OF `claim` moves it;
`NS_M18_HWINFO_PUBLISH` drives the publication check. The two dumps answer two different
questions, and confusing them is the trap:

```
[HWINFO] the record the Trampoline ACTUALLY built @0x01183000:
[HWINFO]   +0x18  OpenPICBaseAddr        = 0xf3040000   <== POPULATED
[HWINFO] 7/15 fields non-zero => producer RAN AND PRODUCED

[HWINFO-PUB]   guest record 0x01183000+0x18  = 0xf3040000   <- the PRODUCER's
[HWINFO-PUB]   forge IRP    0x68ff4000+0xf18 = 0x00000000   <- NEVER PUBLISHED
[HWINFO-PUB]   live  IRP                     = 0
```

**The guest produces the value; it never reaches the IRP the NanoKernel reads.** That is a
**publication** bug, not a missing producer — and it is why host "staging" of `0xF3040000` into
`irp+0xf18` (gated on `NS_NW_HOST_IRQ`) is **forging a value the guest had already computed**.
Field map: `powermac-rom Internal/InfoRecords.a:428`.

#### ⚠ WHICH INSTRUMENT TO USE (and which LIE)

| want | use | do NOT use |
|---|---|---|
| a value at a **mid-block** PC, with registers | `NS_M18_DECODE_TRACE=0xPC:rN,rM` **+ `NS_JIT_INTERP_RANGE=LO-HI`** over the same range | `NS_PROBE_PC` — block-entry only, so it reports a **false zero mid-block** |
| a write into the **arena/IRP** window | a direct atexit READ of the cell | `NS_JIT_WATCH_ADDR` — **arena-blind**; it reports 0 on cells that are provably written (a `NS_JIT_WATCH_ADDR` false-null once cost a whole crack) |
| a device MMIO access under QEMU | QEMU device tracing | `qemu-memwatch-plugin` — **MMIO-blind** (0 hits on the VIA range the guest hammers) |

**RELOCATION:** the Trampoline executes at an **alt (relocated) address** — `0x00205aa8` runs as
`0x4f605aa8`. `NS_M18_DECODE_TRACE` and `NS_M18_STEP_TRACE` **handle both forms** (they print
`00205aa8(alt=4f605aa8)`). **Grep for both**, or you will conclude a store never executed when it
did.

**LIVENESS:** V2 counts anchors separately for each observation unit and address form.
Nonzero anchors witness only those callbacks; zero targets remain UNMEASURED even with
NO_CHAIN, forced interpretation or a manifest's `leader:true` annotation.

**THE RULE, earned five times: a zero is not a measurement until you have proven the instrument
could have SEEN the thing.** Verify the address, verify the instrument is live, verify the reloc
form.

### Machine Layer M2 — reading `[VCLK]` / `[ESCHED]`, and the `NS_SYNTH_DEC` trap

On clean shutdown (or atexit) the virtual clock emits one stats line to stderr:

```
[VCLK] tb_freq=25000000Hz mfspr_dec=N mtspr_dec=N tb_writes=N dec_expiries=N pending=0
```

| Field | Meaning |
|---|---|
| `tb_freq` | TB/DEC tick rate in Hz (reflects the `cpuclock` pref; default 25 MHz) |
| `mfspr_dec` | `mfspr DEC` reads routed through the virtual clock |
| `mtspr_dec` | `mtspr DEC` writes honoured by the virtual clock |
| `tb_writes` | `mttbl`/`mttbu` writes |
| `dec_expiries` | DEC-expiry condition latches (eager from the scheduler or lazy from the read side) |
| `pending` | 1 if the DEC condition was still latched at exit (consumed by M3a's delivery hook) |

⚠ **"Virtual clock" does not mean guest-paced time (2026-09-23, [#1938](https://github.com/khawkins98/NewSheep/issues/1938)).** `VirtClockInitHost`
wires the clock to `vclk_host_now_ns` → `GetTicks_usec()` (Mach `SYSTEM_CLOCK`), so every TB/DEC
value counted above is host time × `NS_TIME_SCALE`. It keeps TB, DEC, VIA and scheduler deadlines
mutually consistent; it does not make two runs agree, and a DEC-polling spin runs for a host-timed
number of iterations. `VirtClockReadDEC` also latches expiry lazily, so a guest `mfspr DEC` can
itself create a pending DEC at a host-time-dependent point. See
[#1938's inventory](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5795873515).

The cold, never-written DEC counter's eventual wrap remains **unmodeled** — a zero there is a gap
in the model, not a measurement. On the paravirtual profile the clock module is never initialized,
so **no `[VCLK]` line is emitted at all**; use the `newworld` profile to observe it, and do not
read the silence as a stopped clock.

`[ESCHED] Canceling timer id:N ns:TTTTTTTTTT` is a **normal shutdown** message, one line per
cancelled timer. Many such lines *outside* shutdown indicate an unexpected queue flush.

**The `NS_SYNTH_DEC` trap.** Post-M2 it is a **deprecated force-override**, not a feature switch:
any non-zero value on the `newworld` profile prints a deprecation warning and forces the pre-M2
synthetic free-running `0 - TB` counter, so `mfspr DEC` returns the legacy value instead of the
real countdown. Before M2 it was the *only* way to get a moving DEC, so **older recipes still set
it** — and a run that inherits one is measuring the legacy counter while believing it measures the
virtual clock. Remove it from any recipe you inherit; the `newworld` profile now provides a real
virtual clock unconditionally.

**Dumping the trace ring from a running (or hung) process.** With `NS_JIT_TRACE_RING=1` the ring
can be dumped from a **live** process without crashing it — no SIGSEGV needed:

```bash
lldb -b -p $(pgrep -x SheepShaver) \
     -o "expression -- (void)ppc_jit_dump_trace_ring()" -o detach -o quit
```

Attach **at most once per run** and detach immediately — repeated lldb attach/detach defers the
host's 60 Hz VBL timer and the ROM's early-boot spin-wait then hangs forever.

### `NS_OFCI_TRACE` / `NS_M18_OFCI_TRACE` — VBL-TOXIC on the HEAVY boot (no hang-free replacement built yet)

**⚠ Caveat confirmed 2026-07-11**
(`docs/archive/2026-07/planning/newsheep/2026-07-11-ofexec-zonegrowth-differential.md`): this
knob's per-call `stderr` flush (`SheepShaver/src/machine/openfirmware_ci.cpp:1566`, `:1598-1603`)
during the early Trampoline OF-CI polling loop **defers the 60Hz VBL timer and hangs the boot
deterministically** at the `/chosen` `mmu` getprop (~150 log lines in), before the 68k driver
window is even reached — **measured 4/4 boots**. This is the same class of disruption as the
lldb-attach VBL gotcha immediately above: it generalizes to *any* per-call stderr-flushing
diagnostic on this boot path, not just lldb attach.

**No hang-free replacement is built.** `NS_M18_OFCI_CENSUS` was planned as one but was never
implemented — do not reach for it. For OF-CI call-volume/behavior questions today, scope this
trace as tightly as possible (narrow env-gated window, short timeout) and accept the per-call I/O
risk, or reason from the guest-visible consequence instead of instrumenting OF-CI directly.

### `NS_ADB_LAT` / `[CUDA] apoll_skipsplit` — a low `drains/s` or a high `apoll_skip` is NOT loss

**Two metrics, both misread here before, both still live** (`NS_ADB_LAT`:
`SheepShaver/src/adb.cpp:282`; the `[CUDA]` autopoll split is generic device telemetry, not an
`NS_CUDA_TRACE` receipt):

- **`units_discarded=0` in `[ADB-LAT]` does not mean nothing was dropped.** It counts only
  `adb_lat_discard()` sites (mode flips and resets); motion dropped by the relative-mode over-cap
  clamp was, until 2026-07-29, counted nowhere, so a run could report `units_discarded=0` while
  silently dropping the surplus of every clamped report ([#416](https://github.com/khawkins98/NewSheep/issues/416)). The `over-cap dropped` line closes
  that gap and prints unconditionally — read both, not `units_discarded` alone.
- **Read `drains/s` and `mean_age`, not `units_out/units_in`.** The backlog is a *net*
  accumulator: opposing motions legitimately cancel between drains, so the ratio's ceiling is
  gesture-dependent (a circle cancels heavily, a straight drag barely at all) and is not a
  fidelity metric.
- **A `drains/s` below the poll rate is not loss**, and **`apoll_skipsplit`'s dominant `empty:N`
  bucket is not a dropped poll either.** The ADB/Cuda bus is polled whether or not the mouse
  moved; a poll that finds nothing to report (NewWorld autopoll ~90.9 Hz, OldWorld VBL ~60.15 Hz —
  different architectural targets, comparing one profile's rate against the other's target is a
  category error) is the normal idle case, not a service limit or lost input.

## Diagnostic environment variables

The complete source-read `NS_*` contract is maintained as records, not as a second
chronological catalogue. Use the generated [diagnostic instrument index](DIAGNOSTIC-INDEX.md)
for names, first source locations, defaults, markers, lane declarations, blind spots, issue
links, supersession, and receipts. The manual sections above and below retain selection and
construct-validity guidance; they do not duplicate the wide inventory.

### Developer environment variables (quick reference)

Moved from the User Handbook: a curated list of the developer switches contributors reach for
most often. It is not the inventory: [DIAGNOSTIC-INDEX.md](DIAGNOSTIC-INDEX.md) is generated and
checked and wins on any disagreement. User-facing per-run overrides (`NS_USE_JIT=0`,
`NS_ARCHITECTURE`, `NS_M18_GUEST_VM_OFF`, `NS_WINDOW_TITLE`, `NS_M18_AUDIO_REFILL=0`) are in the
[User Handbook](USER-HANDBOOK.md#environment-variables).

| Variable | Description |
|----------|-------------|
| `NS_WP3=<stages>` | CPU-contract stage selector (`ns_wp3.h`). `no-dec-ipl-copy`, `line`, `apply`, `trap-latch`, and `rfi-latch` are **default ON** (`line` and `apply` permanent; `NS_WP3=none` retired in [#3340](https://github.com/khawkins98/NewSheep/issues/3340) and refuses startup). Stage 6 `edp-one-page` auto-arms under Coherent VM-on (opt-in under VM-off); Stage 8 `irp-one-page` is opt-in. Comma-separated lists override defaults; unknown, empty, duplicate, or conflicting (`no-dec-ipl-copy`/`edp-one-page` with `NS_M18_EDP_REDIRECT=1`) values refuse startup. See [bounds](#wp3-cpu-contract-experiment-default-off). |
| `NS_READY_CPU=1` | Developer-only, default-off: prints emulator CPU seconds (`[READY-CPU]`) and JIT work counters (`[READY-WORK]` C dispatches; `[JIT-ILOOKUP] hits=` ROM jumps skipping dispatcher) at `[READY]` for busy-host timing comparisons. |
| `NS_IJIT_ROUTE_CENSUS=1` | Developer-only, default-off: counts eligible postpublication canonical IJIT cache lookups and hit routes (exit report separates no lookup from no hit; does not measure CPU time or Finder progress). See [canonical IJIT cache route census](#canonical-ijit-cache-route-census-ns_ijit_route_census). |
| `NS_UI_AUTH=1` | Developer-only, default-off: bounded reads of opaque UI candidates and current ROM window. Requires Darwin (no census since [#2235](https://github.com/khawkins98/NewSheep/issues/2235); default on in `heavy-finder-v0227-vmon`); read failures stay unavailable, not absent alerts. See [measurement scope and limitations](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1419-WINDOW-AUTH.md). |
| `NS_UI_SELECTION=1` | Developer-only, default-off: candidate producer capture (requires `UI_AUTH` + caller continuation). Bounds interpreter handler pairs and source-frame candidates without identifying an error from a cell value ([measured selection campaign](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1419-SELECTION-PROVENANCE.md)). |
| `NS_UI_SOURCE_ROUTE=1` | Developer-only, default-off: current source/frame route capture after authenticated survey return (requires `UI_AUTH` + continuation; mutually exclusive with `UI_SELECTION`; selected accessor backing is not architectural PA). See [measured scope and refusals](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1440-SOURCE-FRAME-ROUTE.md). |
| `NS_JIT_NO_HEARTBEAT=1` | Suppress periodic heartbeat, diagnostic-log, boot-stall, and HOT-PC/HOT-68K output (exact `1` only; explicitly armed ring/memory dumps and periodic seeds stay live). |
| `NS_JIT_VERIFY=1` | Differential verify: re-run every JIT block through interpreter and compare. Extremely slow. |
| `NS_JIT_NO_ROM=1` | Keep ROM interpreter-only, JIT only RAM |
| `NS_M18_DR_STACK_TRANSITIONS=1` | Developer-only exact-`v02.27` stack/context census (default off, observe-only; incomplete/rejected evidence reports `INCONCLUSIVE`). |
| `NS_JIT_NO_CHAIN=1` | Disable block chaining |
| `NS_JIT_TRACE_RING=1` | Enable block-level execution history ring |
| `NS_JIT_CACHE_KB=N` | Override code cache size in KB (default 262144 = 256 MB) |
| `NS_JIT_DIAG_LOG=/path` | Write diagnostic evidence verbatim to an explicit durable path (does not update `/tmp/jit_diag.log`). See [Diagnostic-log retention](#diagnostic-log-retention). |
| `NS_JIT_PROFILE=/path` | Write execution profile on clean shutdown (hot blocks + `[JIT-COMPILED-MIX]` per-class op counts incl. `AltiVec=N`) |
| `NS_FORCE_ALTIVEC=1`/`=0` | Dev override for the `altivec` pref (force AltiVec advertisement on/off regardless of prefs) |
| `NS_TIME_MODE=deterministic`/`host`/`clamp` | Guest-time preset ([#2036](https://github.com/khawkins98/NewSheep/issues/2036)): `deterministic` (work-paced), `host` (wall time), or `clamp` (default). Explicit time switches override it with `[TIME-MODE] UNSUPPORTED`. |
| `NS_DUMP_ROM=/path` | Dump full decompressed post-patch ROM image at startup for offline disassembly (NewWorld `.rom` files are compressed). |
| `NS_PROBE_PC=0xADDR[:fields][;…]` | No-recompile register/memory dump at block-entry PCs (`rN`, `[0xADDR]`, or omit for full dump; logarithmic sampling; up to 8 PCs, 16 fields each). See [Which tool for which question](#which-tool-for-which-question) for examples and [probe blindness](#-which-engine-runs-your-code--probe-blindness-read-before-trusting-a-silent-probe) for limits. |
| `NS_SEED_MEM=…` | No-recompile guest-memory poke: immediate `0xADDR=0xVAL` (at NW-trampoline-end) or PC-triggered `0xPC:0xADDR=0xVAL` (first JIT visit of `0xPC`); up to 16 semicolon-separated 32-bit writes; MMIO refused. See the [instrument index](DIAGNOSTIC-INDEX.md). |
| `NS_ROM_LENIENT=1` | **ROM porting tool.** Force lenient `PatchROM()` mode on unadmitted `ROMTYPE_NEWWORLD` (no-op on OldWorld): pattern misses log `[ROMPATCH] SKIP <name>` and continue instead of aborting. Sealed-manifest families auto-use bounded relocated search; 9.0.4 G4 ROM auto-enables by checksum. See [ROM patching diagnostics](#rom-patching-diagnostics-rompatch). |
| `NS_ROM_PATCH_TRACE=1` | **ROM porting tool.** Log every `find_rom_data` search as `[ROMPATCH] find_rom_data [...] -> HIT/RELOCATED/MISS` (zero cost when unset; pair with `NS_ROM_LENIENT=1`). |
| `NS_ROM_NO_904=1` | Opt out of checksum auto-detected 9.0.4 lenient mode (does not disable manual `NS_ROM_LENIENT=1`). |
| `NS_ROM_COMPAT_PARITY=/absolute/container` | **Developer safety gate.** Re-decode container, apply [#391](https://github.com/khawkins98/NewSheep/issues/391)'s sealed plan + 4 modeled mutators, require exact 4 MiB equality, and exit before guest run (does not widen ROM support; prefer `make test-rom-patch-parity`). |
| `NS_GUEST_DATA_MMU=1` | **Test-harness-only (inert in production).** Gates canonical Effective data-MMU route only in synthetic `v02.27` opcode tests (`jit-test/run-data-mmu.sh` / `run-instruction-mmu.sh`), not `guest_dsi_live.cpp`. |
| `NS_M18_AUDIO_NATIVE_PASSTHROUGH=1` | Legacy silent escape hatch resuming native `PlaySourceBuffer` without mirroring PCM (differential diagnosis only; superseded by default refill). |

## RPC guest memory inspection

A running SheepShaver exposes a C2.0 RPC server at `/tmp/sheepshaver-<pid>` (`rpc.h`) for live
inspection without lldb:

| Method (id) | Args | Reply |
|---|---|---|
| `mem_search` (23) | `(uint32 value, uint32 start, uint32 end)` — `0` defaults to full RAM | `{"matches":["0x..."],"count":N,"truncated":bool}` (max 1000 hits) |
| `mem_read_json` (24) | `(uint32 addr, uint32 count)` — `count=0` defaults to 64, max 4096 | `{"addr":"0x...","hex":"word0 word1 ..."}` (4-byte aligned, big-endian) |
| `input_trace_phase` (40) | `(int32 phase)` | ACK. Advances gated input-trace phase marker so captures cover the test window rather than filling from boot (observation-only). |
| `input_cursor_point` (41) | `()` | `"x,y"` — guest's **current** cursor point via dual-page low-mem view (deliberately a point, not cumulative min/max bounds which caused a retracted FROZEN verdict in [#1128](https://github.com/khawkins98/NewSheep/issues/1128); read-only). |

`mem_search`/`mem_read_json` validate RAM/ROM/kernel bounds (`mem_read_json` returns `0xDEADC0DE` for
unmapped addresses) and have no standalone CLI wrapper (consumed over Unix socket by Inspector or
scripts).

## Physical write observer range

*(Developer and research observers — off by default, not for ordinary guest runs.)*

- **`NS_LOWMEM_WRITE_OBS=1` / `NS_LOWMEM_WRITE_OBS_END`:** `=1` prints stderr summaries; a file path
  writes per-page reports. `NS_LOWMEM_WRITE_OBS_END=01000000` extends the exclusive physical upper
  bound through the NanoKernel window (default `00eff000`). Parsed once at arming as hex digits
  (optional `0x`/`0X`) within `00eff000..01000000` inclusive; empty, signed, whitespace, junk,
  overflowing, or out-of-range values refuse with a receipt (end knob alone does not arm). Counts
  assign to write start page; pre-bomb bitmap clips spans at the end. Perturbs timing, misses
  flat/legacy-JIT inline stores, and does not replace `NS_M18_NK_WINDOW_GUARD`; zero counts need a
  phase-local positive witness (`consulted` counts alone do not certify). See
  [diagnostic index](DIAGNOSTIC-INDEX.md).
- **`NS_INPUT_PHASE_RUN`:** Requires a 32-char lowercase hex token for bounded ordered VNC/SDL3
  keyboard-phase receipts on hardware ADB; requires a separate genuine guest endpoint, refuses
  contamination/incomplete coverage, and does not prove app completion
  ([ordered phase accounting](#ordered-keyboard-phase-accounting-default-off)).
- **`NS_M18_ACTUAL_TAIL_SCALAR=1`:** Retains bounded history of interpreted `SUBPAGE` tail scalar
  buffers with backing pointers and DR-local controls; establishes neither 68k opcode, branch
  producer, nor successful mapping
  ([accessor observation contract](#actual-detached-tail-scalar-buffer-observer)).
- **`NS_NATIVE_TRANSITION_OBSERVER=1`:** Requires `NS_NATIVE_TRANSITION_NONCE` (16–64 ASCII
  letters, digits, `_`, or `-`; invalid identity refuses). Latches at first architectural register
  setter; records pre/post `MSR`, `SDR1`, `SR0..15`, and initialized `BAT0..3` at the shared MSR
  setter and interpreted `SDR1` assignment with PID/CPU and ordered packets (`BAT4..7` uninitialized
  and never read). Emits ≤128 ordinary + 3 reserved first-edge/nonzero records plus exit
  coverage/drop summary (missing summary = incomplete). Proves neither native ownership nor VM
  activity; data/fetch/HLE/device coverage unmeasured; changes no policy; timing cost unmeasured.
- **`NS_PASSIVE_CALLER_OBSERVER=1`:** Requires independent `NS_PASSIVE_CALLER_NONCE` (16–64 ASCII
  letters, digits, `_`, or `-`; invalid identity refuses). Records bounded writer/branch window
  without changing serving policy; caller readiness, native ownership, and runtime coverage stay
  unmeasured; nonce does not replace slot/build/media identity
  ([passive caller observer contract](PASSIVE-CALLER-OBSERVER.md)).
- **`NS_TEST_PRAGMATIC=1`:** Private synthetic opcode fixture (`_STATE`/`_MEMORY`) owned by the
  [bounded CPU differential driver](../jit-test/PPC-DIFFERENTIAL.md); runs before prefs/device
  startup and is not a guest launch setting.

## Instruments (caveats are load-bearing)

> **★ The canonical tooling matrix — "which tool for which question" + the per-tool BLINDSPOT column +
> the verification workflow — lives in [`SheepShaver/docs/DIAGNOSTICS.md` §Which tool for which
> question](DIAGNOSTICS.md#which-tool-for-which-question).** Keep ONE matrix there;
> the entries below are the load-bearing caveats, not a competing list. Pre-flight every boot with
> `SheepShaver/tools/core/check-build-fresh.sh` (stale-build guard).
>
> **To DISCOVER which tool exists for a question** (the full `NS_*` env-var catalog — every gate,
> its marker, `file:line` — plus a question-keyed router), use
> [`SheepShaver/docs/DIAGNOSTIC-INDEX.md`](DIAGNOSTIC-INDEX.md). It is the WIDE
> index (coverage); DIAGNOSTICS.md is the DEEP one (blindspots). E.g. *"where did a context switch
> go?"* → `NS_DIAG_RFI_PROBE` (`[RFI-SEEN]` source→`srr0` target) — the tool that one ~8-boot
> discoverability miss was looking for.

For a loader that copies code and immediately enters it with `rfi`, add
`NS_DIAG_RFI_COMPARE=SRC,DST,LEN` (hex, comma-separated). The one-shot
`[RFI-COMPARE]` record fires only when `SRR0` falls inside the declared destination and prints
four physical words and four ordinary data-side words at the corresponding source/destination,
together with current MSR and SRR1. The two views are deliberately separate: agreement does not
prove an instruction-side mapping, while disagreement proves an address-view split. It is a
handoff snapshot, not a writer history; use the TraceDB seams when the words changed between the
copy and `rfi`. TraceDB records store operands, not post-store readback, so an ignored host fault
can still produce a record; pair a suspected copy with this committed-memory snapshot.
>
> **★★ COORDINATOR BRIEF RULE — L2/L3 "capture-once" tools FIRST, and NAME the tool path in the agent
> brief.** Before writing any diagnostic/differential brief, map the question to the capture-once tool so
> the agent does NOT default to a re-boot-per-hypothesis probe safari (a repeat miss — the coordinator
> under-named these in a 2026-07-10 trigger-crack brief and had to patch it mid-run):
>
> | Question | Tool to NAME in the brief |
> |---|---|
> | Does adding/removing gate/input X advance the boot? (closed-loop, intervention-over-inference) | **`tools/ss-converge.py`** / **`tools/fleet-boot.py --ddmin`** |
> | Where does 68k control-flow first split from the oracle? | `NS_DR_R24_STREAM` + `SheepShaver/tools/diagnostics/r24-pathdiff.py` / `SheepShaver/tools/diagnostics/ss-trajdiff.py` |
>
> Full catalog: [DIAGNOSTIC-INDEX §Level 2/3](DIAGNOSTIC-INDEX.md). Rationale + the
> "reach for these BEFORE re-booting" rule: memory `feedback_l3_tools_first`.
>
> **★ For an ORACLE-vs-HEAVY DIVERGENCE question ("why does HEAVY do X while a working boot does Y?" /
> "where does HEAVY's path first split from the oracle?") — reach for the DIFFERENTIAL toolchain, NOT a
> single-PC probe safari** (a 2026-07-05 audit caught Q4 re-deriving a prior finding this way):
> - 68k control-flow first-divergence: **`NS_DR_R24_STREAM=/path`** (non-wrapping 68k-PC trajectory;
>   optionally arm at an exact common anchor with `NS_DR_R24_START_PC=0xPC` and cap with
>   `NS_DR_R24_STREAM_MAX=N`; twin of the oracle's `NS_R24_STREAM` / `NS_R24_START_PC`) → **`SheepShaver/tools/diagnostics/r24-pathdiff.py`**
>   (first-divergence, symbolized) or **`SheepShaver/tools/diagnostics/ss-trajdiff.py`+`SheepShaver/tools/landmarks/101.yaml`** (landmark
>   ladder, truth-protocol-guarded). Oracle side: **`tools/ss-oracle-traj.py`** (record-once/query-many).
> - System-RAM-band 68k execution: **`NS_M18_TRACE_68K=0xLO-0xHI`** (Lane-B RAM tracer, NK-resume-safe).
> - PC-SET reach census (did any of {PCs} run?): **`NS_M18_REACH=0xPC1[:regs],0xPC2,…`** (crash-flushed).
>   **⚠ LEADER-address false-MISS:** `NS_M18_REACH` and `NS_PROBE_68K` match `r24 == target` EXACTLY,
>   but a 68k instruction decodes with `r24 = leader + 2` (prefetch) — so a probe/census armed on a
>   68k function **LEADER** address systematically reads `MISS`/`0-hit` even though the code runs every
>   time. **Arm at `leader + 2`** (`0x500112a2`, not leader `0x500112a0`) **or use `NS_DR_R24_STREAM`**
>   (ground-truth, immune). **Every `0-hit`/`MISS` from a leader-address probe is SUSPECT** — this
>   artifact produced the falsified [#101](https://github.com/khawkins98/NewSheep/issues/101) "HEAVY never issues the `'pwpc'` connect / issuer `0x500112a0`
>   0-hit / conn-ctx `0x000ac498` empty" line (R1 `docs/archive/2026-07/planning/newsheep/2026-07-12-101-r1-startboot-skip.md`
>   proved the issuer runs 11× at `+2`, same-run). Cf. memory `feedback_prefetch_plus2_anchor`.
> Known gap (2026-07-05): no tool yet does the oracle-vs-HEAVY *System-RAM-band* sequence diff; the
> `ss-trajdiff` [#101](https://github.com/khawkins98/NewSheep/issues/101) verdict is UNDETERMINED pending a QEMU `pcs=` plugin mode (last-mile tool to build).
>
> **★ BEFORE trusting any oracle-vs-HEAVY diff, read the trust protocol** ([#184](https://github.com/khawkins98/NewSheep/issues/184)):
> `docs/archive/2026-07/planning/newsheep/2026-07-06-qemu-differential-trust-protocol.md`. HEAVY runs the ROM in place;
> the oracle runs the LOADED System from RAM — so a raw VA diff can lie. The protocol gives the confound
> table (each -> NORMALIZE / FENCE / FIX), the pre-flight checklist, and the claim-classes that are NOT
> QEMU-differentiable (System-code VAs C2, OF-CI load mechanism C5, MMIO C6 — **fence, do not diff**).
> Load-bearing for A0 ([#194](https://github.com/khawkins98/NewSheep/issues/194)). Key fix: a ROM-VA TRUE-NEG on an oracle 68k landmark tracer can mean "oracle ran the
> System path" not "absent" (C4) — use `qemu-r24-plugin NS_R24_NOFILTER=1` for System-RAM flow.

- **`NS_M18_DECODE_TRACE=0xPC[:fields][;…]`** records bounded, sampled PC observations.
  Its [V2 contract](#decode-trace-v2-observation-contract) replaces the old global negative
  certificate. OFF remains unset/empty/literal `"0"`; static/relocated requested forms are
  matched separately. Companion: **`<repo-root>/tools/kdp-layout.py --sdr1 0x…`** names KDP cells.
- **`NS_JIT_NO_CHAIN=1`** improves legacy dispatcher visibility but cannot repair canonical
  or raw-arena blind spots. Changing it changes the execution configuration; a zero is still
  not a whole-engine negative.
- `NS_PROBE_PC=0xPC[:fields][;…]` — PPC block-entry only (max 8 PCs/run, logarithmic
  sampling: visits 1,10,100…). Fields: rN, [0xADDR], [rN:SIZE]. **68k PCs are
  probe-blind for NS_PROBE_PC** — use `NS_PROBE_68K=0x68KPC[:N]` (68k regfile + PPC
  context at the DR dispatch hook, first N matches linear, edge-triggered; r24 word+2:
  to catch word X probe X+2 — **this is load-bearing: the M9→M13 "`0x5000ED08` never runs"
  keystone was a FALSE NEGATIVE from probing `ed08` instead of the post-`lhau` `ed0a`;
  five milestones built on it. A "never fires" from this exact-match probe is UNPROVEN until
  ring-confirmed — see the archived
  [`2026-06-14 finding`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/LEARNINGS-2026-06.md#2026-06-14--a-load-bearing-never-from-an-exact-match-probe-is-the-highest-risk-claim-in-the-project)
  plus M13-FINDINGS §C-pin.8**) or
  `NS_DR_R24_RING=1` (ring is 2M entries, last-4 dedup —
  dedup now COUNTS: dump prints `PC*N` for suppressed repeats; flushed on SIGSEGV
  directly+early in the crash handler since 2026-06-12 — mid-run watch/stall trace dumps
  no longer eat the crash once-shot; SIGTRAP deaths still produce NO dump).
  **Probes cannot count** — land a counter (the `exc=` tuple idiom) for counts; or
  `NS_PROBE_LINEAR=1` (+`NS_PROBE_CAP=N`, default 32) fires probes on EVERY visit up
  to the cap so short sequences become readable.
- **⚠ BACKING-SPLIT (HEAVY, load-bearing — added 2026-06-20):** on the HEAVY arena path low-mem
  `[0..0x3000)` exists in TWO host copies — the PPC vector page at NATMEM phys-0, and the 68k
  emulator's PRIVATE `NATMEM_EMU` page (what the 68k actually reads/writes). `NS_M18_PAGED_READ`
  prints BOTH for `va<0x3000`: the **`EMU-PAGE` line is the 68k's value**, the plain NATMEM line is
  the other copy. Reading the wrong one makes producer cells (`[$10c]`/`[$2a6]`/`[$120]`/`[$db0]`…)
  falsely read 0. A "writes landed" readback into the NATMEM/IDENTITY copy does NOT prove the 68k
  reads that copy. Cells `>=0x3000` (ROM `0x50xxxxxx`, RAM, the `0x1fffffxx` BootGlobs) are single-copy
  and immune. (This defeated several measurements in the A-line/CompBootStack recon.)
  **⚠ RETIRED (`#2871 Phase C / #3509`) — `NS_M18_LOWMEM_COHERENT` removed; shared lowmem is now unconditional.**
  Historically (`2026-06-22`, commit `2b4e7f52`), `NS_M18_LOWMEM_COHERENT` skipped the `[0..0x4000)`
  private overlay so the 68k shared `NATMEM|0`. Under Coherent Memory (`#2871 Phase C / #3509`),
  shared low memory is unconditional (`S1-LOWMEM` / `ns_xlate_host_thread_pa`), and the switch is
  deleted from shipping code; read legacy `EMU-PAGE` vs `NATMEM` notes as pre-Coherent history.
- **⚠ READ THE RELOC COPY for executed NK code (added 2026-06-21):** disasm/`NS_M18_PAGED_READ` the
  **reloc** copy (`0x00f1xxxx` = static `0x50xxxxxx` − `0x4f400000`), NOT the static copy — they can
  differ at the exact gating instructions (a concrete instance of the executed-binary rule; the S3
  RunAlternateContext handler `0x00f14420` differs from static at `+0x28`/`+0x30`). Also: `NS_M18_PAGED_READ`'s
  `:len` is **DECIMAL** (`atoi`) — `:0x10` clamps to 1 word, pass `:16`. And `NS_PROBE_PC` is JIT
  block-entry ONLY — blind to interpreted NK handlers in the decode-cache loop; use `NS_M18_STEP_TRACE` /
  `NS_M18_DECODE_TRACE` there.
- **⚠ THE DR68K / `NS_DR_R24_RING` `r24` IS PREFETCH+2 (added 2026-06-21):** the ring's `r24` is the
  *prefetched* 68k PC; the **executing** instruction is at **`r24 − 2`**. A long CR0/`tst.w` "JIT drops
  CR0.EQ" investigation (issue [#23](https://github.com/khawkins98/NewSheep/issues/23)) was a FALSE ALARM built on reading `r24` as the executing PC — REFUTED
  (no JIT/CR0 bug on the boot-validation path; confirmed via `NS_JIT_CR0W_LOG` + instrument-free A/B +
  cell-identity disasm). To catch executing word X, look for `r24`==X+2.
- **⚠ STATIC BLOCK-ADJACENCY ≠ TEMPORAL ORDER (added 2026-06-21):** do NOT infer execution order from an
  ARM64 dump's (or a disasm's) spatial block layout — read the per-event `r24` timestamps from the ring.
  Spatial adjacency reasoning was a contributing leg of the refuted CR0 investigation.
- **⚠ `NS_M18_REACH` MISS ON A NON-BLOCK-LEADER IS INCONCLUSIVE (added 2026-06-28, slice-13):** REACH
  latches at JIT **block-entry**, reading `gpr(24)` = the 68k block-**leader** PC (`ppc-cpu.cpp:5339`). A
  **HIT means definitely executed**; a **MISS only means "not a sampled leader"** — for a mid-block
  `jsr`/`bsr` site or an instruction consumed inside a block, the MISS does NOT prove un-execution. Routine
  *entries* reached by a call ARE leaders (their MISS is meaningful); mid-routine call-SITES are not. This
  caveat retroactively SOFTENED slice-10's "StartBoot-middle bypassed" (it rested on non-leader MISSes).
  To prove a non-leader executed/abandoned, use an A/B (e.g. the #80-inert finding), `NS_JIT_TRACE_RING`, or
  read the resulting state — not a bare REACH MISS.
- **⛔ `NS_M18_REACH` `in-arena hits=K` IS A SAMPLE COUNT, NOT AN EXECUTION COUNT (added 2026-09-04,
  [#1166](https://github.com/khawkins98/NewSheep/issues/1166)):** the latch increments when `r24` is observed equal to the target at an in-arena DR dispatch
  boundary, so `K` inherits `r24`'s block-boundary/prefetch bias — sampling density varies per ADDRESS
  with how the JIT splits blocks around it. Proven with **no oracle** by three DOMINANCE VIOLATIONS in
  one run (a `bne` reachable only by falling through an `addq` counted 60,639 vs the `addq`'s 26,048;
  adjacent instructions differed by 2.3×). A **HIT still proves reachability**; **never** compare `hits=`
  between addresses, call it "loop iterations", or derive a rate from it. **To COUNT, use
  `NS_DR_R24_STREAM`.** `docs/archive/2026-11/newworld-boot/I1166-REACH-COUNTS-ARE-NOT-EXECUTIONS.md`.
- **⚠ CHECK `postpublish=` IN AN `NS_DR_R24_STREAM` HEADER BEFORE QUOTING IT (added 2026-09-04, [#1166](https://github.com/khawkins98/NewSheep/issues/1166)):**
  a stream armed at an early anchor fills its token budget immediately and can close before
  `[NW-VM-SHADOW] INSTALLED`. The header then reads `postpublish=0` and the measured window is **early
  boot, not the post-publish dwell** — even in a run that did reach the publish. Arm late (at the anchor
  you actually mean) when the question is in-dwell. Worked example:
  `docs/archive/2026-11/newworld-boot/I1166-TICK-PROC-DISASSEMBLY.md` §7.3.
- **`NS_M18_REACH` extended fields (added 2026-07-01):** field list now accepts `[0xADDR]` entries to capture a 4-byte guest long (big-endian) at the same in-arena staleness guard as registers — honors `NATMEM_EMU` so `[0x220]`/`[0x2a6]` read correctly. HIT output shows `in-arena hits=N`; when `N>1` a second `LAST` line reports the FINAL dispatch's field values (stall state). **⛔ `in-arena hits=N` is a SAMPLE count, not an execution count (corrected 2026-09-04, [#1166](https://github.com/khawkins98/NewSheep/issues/1166))** — never compare it between addresses or read it as loop iterations; use `NS_DR_R24_STREAM` to count. See `docs/archive/2026-11/newworld-boot/I1166-REACH-COUNTS-ARE-NOT-EXECUTIONS.md`. Full syntax: `SheepShaver/docs/DIAGNOSTICS.md` (NS_M18_REACH row).
- **`[BOOT-SIG]` consistency gate (added 2026-07-01):** every `ss-slot-boot.sh` run writes `[BOOT-SIG]=<12hex>` to the wrapper's stderr (which a capture need not retain) and records `boot_sig=` in `$RUNDIR/launch`. To compare retained runs, use `grep '^boot_sig=' "$RUNDIR/launch"`; **when two runs disagree, check their SIGs first** — a mismatch means different build/ROM/flags and the comparison is invalid. `SheepShaver/tools/README-slots.md` (BOOT-SIG section).
- **`NS_M18_TRACE_68K` — NK-resume-safe 68k-RAM control-flow tracer (added 2026-06-28, PR [#154](https://github.com/khawkins98/NewSheep/issues/154)):** the
  68k-RAM execution-window instrument (default-OFF). `=1` rings the last 512 distinct genuine 68k PCs
  (atexit + on SIGSEGV); `=0xLO-0xHI` adds `[T68K-RANGE]` enter/exit; `NS_M18_TRACE_68K_WATCH=a1,…` adds
  poll-based `[T68K-STORE]`. NK-resume-safe (scalar-only ring, in-arena `bpc` gate) where `NS_PROBE_68K`
  crashes. Full ref: `SheepShaver/docs/DIAGNOSTICS.md`.
- **⚠ `NS_INTERP_RING=1` is the WRONG interpreter for HEAVY (added 2026-06-20):** it hooks the kpx
  decode-cache interpreter, NOT the aarch64 `ppc-jit` that runs the arena emulator → EMPTY for
  HEAVY-JIT'd code. And **`GATE3: out-of-range PC …` log lines are the cold/interp dispatch path
  only** — they do NOT mean a region is interpreted (this red herring derailed the EmulOp-bridge
  hookability call: the F-line raise region is JIT mid-block, not interpreted). To prove a PPC PC
  executes when it's mid-block + JIT'd, neither NS_PROBE_PC (block-entry only) nor NS_INTERP_RING nor
  the GATE3 log suffices — that confirmation is currently tooling-blocked.
- **`[NW-PROG …]` boot-progress readout** (atexit; was `[PROGRESS]`, renamed 2026-06-13) —
  discrete per-signal lines (`config`/`nk-stage`/`dr68k`/`sched`/`irq`), each greppable
  with a score word + inline threshold context (spec: DIAGNOSTICS.md "[NW-PROG] readout").
  The standing signal `make nw-northstar` wraps it (all-on boot → `[NW-PROG verdict]`,
  report-only). **CAVEAT (load-bearing): the all-on boot is ~50/50 non-deterministic
  between a clean park and a post-EXT frontier crash (variable `ea`, often before atexit)
  — a bare SIGSEGV is NOT a regression.** Classify by durable markers (`[DR68K] first
  instruction`, `EXT delivered #1`), never by crash presence. See the archived
  [`2026-06-13 finding`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/LEARNINGS-2026-06.md#2026-06-13--nw-frontier-boot-is-non-deterministic-a-bare-sigsegv-is-not-a-regression).
- Crash-boot ring reach: `NS_RING_WINDOW=0xN` overrides the NS_JIT_TRACE_RING capacity
  (default 0x40000; 0x200000 is the smallest that retains the DSAT ~3.39M window at the
  ~4.48M crash, 108 B/record) and `NS_RING_DUMP_FROM=0xSTART[:0xEND]` clips the dump to
  absolute record numbers (dump file now has a `# records #A..#B …` header line).
  Full retention math: DIAGNOSTICS.md "Instrument batch".
- **Ring dumps are read with `<repo-root>/tools/ring-walk.py`, not by eye** — point it at a boot
  log, a ring dump, or a slot rundir: `--window START:END` (absolute record numbers),
  `--r24-flow` (68k-PC transitions; odd-PC/odd-delta flagged DESYNC-CANDIDATE),
  `--find-pc 0xPC`, `--regs-at REC`. It follows the log's "dumped to" pointer and
  warns when /tmp/ns_jit_ring.txt is stale (shared across runs); `--ring` overrides.
- `NS_JIT_WATCH_ADDR=<HEX,no-0x>[:LEN]` — parser is HEX; requires `NS_JIT_TRACE_RING=1`.
  **It is a CHANGE detector — blind to value-identical writes** (a zero-over-zero store
  never trips the `[WATCH]` line; use a counter/adjacent discriminator). Two blindness
  mitigations landed 2026-06-12: **span form** `ADDR:LEN` (bytes, hex, cap 0x10) watches
  every word of a multi-word lowmem long (`168:8` covers Ticks' LSB word 0x16c — Task B's
  "Ticks did not move" was watch-word-blind), and **`[WATCH-SAMPLE]`** lines at
  logarithmic record counts (1,10,100,…) prove frozen-vs-moving without a change edge.
  Slot cap is 8 words (spans consume one slot per word). `NS_JIT_WATCH_DUMPS` default 3
  exhausts on early lowmem-init hits — use =8 + a narrowed set for late events.
  `NS_JIT_WATCH_DUMP_MATCH=ADDR:OLD:NEW` selects which changed word spends that
  dump budget (hex fields without `0x`; aligned address). `OLD=*` matches any
  prior value, for example `547e08:*:0096b8c0` for [#2043](https://github.com/khawkins98/NewSheep/issues/2043)'s late descriptor
  binding. Other changes still print `[WATCH]`, update the baseline, and can
  trigger FOLLOW. Invalid syntax disables dumps and prints an error; unset
  preserves the normal first-changes budget. This observes a JIT record
  boundary, not the exact guest writing instruction.
- **R-II9 DOWNGRADED (2026-06-12, instr-hardening re-test): `NS_PROBE_LINEAR=1` no
  longer crashes under the delivery regime** — 0/2 at HEAD (full env-on + 8 probes +
  ring + r24 ring) vs the original 2/2 on pre-`2a452166` code (the ClearInterruptFlag
  lost-edge race fix is the plausible retirer; the probe path is read-only, so LINEAR
  could only perturb timing). OK to combine again. Standing rule unchanged: hold
  instrument sets constant across A/B boots (the frontier class is timing-sensitive —
  ring-slowed boots park, no-ring boots spin in the NK); if a LINEAR-correlated crash
  recurs, re-raise R-II9 with the new tuple (note in INTERRUPT-INJECTION-RECON.md).
- `NS_SEED_MEM`, `NS_EXC_ENTRY=0xINT[,0xSC[,0xEXT]]` (no-comma form preserves the syscall
  default), `NS_CUDA_TRACE=1`, `NS_INTERP_RING` — see DIAGNOSTICS.md.
- **`deferred_native` is a RE-POLL count post-`3cb3b16e`** (wake-up re-arm: one deferral
  episode can contribute up to 65536 counts) — never compare it across that commit.
- **`NS_PROBE_68K` is nested-execute-blind**: it hooks the DR dispatch loop, so 68k code
  run via host-side `Execute68k()` excursions never hits the probe (it "never fires"
  ≠ "never runs").
- **mtspr-DEC capture is default-on** in the `[VCLK]` exit dump (`21704614`): last-8
  (value@PC) ring + zero/tiny/small/mid/msb value-class buckets — the DEC-cadence
  evidence channel. For an exact bounded sequence, use `NS_DEC_WRITE_TRACE=N`;
  QEMU's matching read-only channel is mmtrack `MMTRACK_DEC_RING=N`.
- **QEMU differential rig** (`SheepShaver/tools/qemu_oracle/qemu-rig.sh` + `qemu-mon.py`) —
  behavioral reference oracle for NewWorld/mac99 boot (shipped 2026-06-12). Use when a
  Task-0 question is "what does the guest do on a working boot?" — answers by observation
  instead of static RE. Invoke: `bash SheepShaver/tools/qemu_oracle/qemu-rig.sh --timeout 50` →
  `python3 SheepShaver/tools/qemu_oracle/qemu-mon.py --sock /tmp/qemu-rig-*/mon.sock '<cmd>'`.
  Pass `--ladder ''` to disable intermediate ladder probes; the final timeout
  stage/screenshot still runs. For a sound one-PC 68k reachability verdict, use
  `ss-oracle-reach.py`: it rebases only the canonical ROM windows
  (`0x50000000..0x503fffff` ↔ `0xffc00000..0xffffffff`). Other PCs are raw QEMU
  probe addresses. In particular, a loaded-System PC such as oracle `0x004cf310`
  must stay unchanged and is valid only for that measured relocation/configuration;
  **relocated System addresses are not cross-rig portable identities**.
  **Two load-bearing caveats:**
  (1) **Behavioral oracle only, never address oracle** — QEMU mac99 MacIO is at PCI
  BAR0 `0x80000000` (not `0xF3000000`); VIA=`0x80016000`, SCC=`0x80012000`. Never cite
  QEMU MMIO addresses as reference values for our machine layer.
  (2) **QEMU's Cuda model handles 60 Hz ticks internally** — hardware watchpoints on
  the VIA MMIO range never fire during interrupt handling in QEMU. On real hardware,
  Cuda asserts VIA IFR bit 3; Mac OS's Cuda driver may read it. "MMIO never read" is a
  property of QEMU's model, not of Mac OS in general — `dev_via6522` may still need to
  present the correct IFR bit via the Cuda protocol.
  Oracle scope: valid from NK entry onward (OpenBIOS ≠ Apple OF pre-NK).
  **Device-tree oracle (2026-06-13): the rig now auto-captures `info qtree` + `info mtree`
  to `<rundir>/device-tree.txt`** — every device + gpio-in/out wiring + MMIO size, and the
  live memory map incl. the escc-legacy alias table + NVRAM placement. Use it for the
  topology/wiring/NVRAM questions the milestones otherwise re-derive from QEMU C source.
  Same caveat (1): the addresses are QEMU-assigned (MacIO BAR0 0x80000000) — wiring oracle,
  NEVER our reference addresses.
  Pitfalls: archived
  [`2026-06-12 QEMU-rig journal`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/LEARNINGS-2026-06.md#2026-06-12--qemu-rig-bringup-five-pitfalls-to-know-before-using-it).
  First-session findings: `docs/archive/2026-06/machine/VIA-IFR-RECON.md`.
- **MixedMode caller-chain pair** (`SheepShaver/tools/qemu_oracle/qemu-rsp-ppc.py` + `qemu-mmtrack-plugin.c`,
  shipped 2026-07-06) — answer "who CALLED this native worker ACROSS a 68k<->PPC MixedMode switch?"
  when naive LR back-chaining dies on the synthetic `0xfe..` MixedMode returns. Born S40/[#101](https://github.com/khawkins98/NewSheep/issues/101) to name
  the caller-chain into the ROM CFM connect worker `0x500e2544`; both pierce the switch FORWARD. The
  `.py` is a PowerPC debugger against QEMU's gdbstub (Apple Silicon has no PPC gdb) that single-steps
  across to read the live 68k PC (r24); the `.c` plugin keeps a MixedMode-aware forward shadow call
  stack and dumps the chain plus `r1,r8,r11,r16,r17,r18,r22,r24,lr,ctr` at `MMTRACK_TARGET`; its
  `MMTRACK_PC_EVENTS[_RAW]=P[@W],...` mode emits a word-guarded sparse live sequence beside QEMU device
  events for interrupt-lifecycle differentials.
  Obviated the DingusPPC ask. READMEs:
  `SheepShaver/tools/README-rsp-ppc.md`, `README-mmtrack.md`. **Caveats:** (1) mmtrack arena band must
  span the whole emulator blob `0x68000000-0x68100000` (narrow 0x6806x core = a spurious frame per 68k
  insn); (2) a blob-exit `r24` can be a DATA pointer, not a code PC — validate by disasm before citing
  it (e.g. `0x0006fee2` is a parcel-image data ptr, not the enumerator PC); (3) `qemu-rsp-ppc.py` — QEMU
  RESUMES on client disconnect, so do the whole capture in one connection.
- ROM dumps — canonical location: the **dumps root** (`NS_DUMPS_DIR`, or see
  [Developer dumps root](../../docs/planning/newsheep/ASSETS-AND-TOOLING.md#developer-dumps-root)) with `MANIFEST.txt`
  (filename + md5 + provenance). `rom901_inventory.bin` = RAW (md5 7b1378be…, 16
  placeholder words at file 0x36e8c0); `rom901.bin` = PATCHED (md5 d1a267a9…,
  re-baselined 2026-06-12 post-f808a7fb — the EMUL_OP tail now applied; the previous
  image preserved as `rom901_pre-f808a7fb.bin` md5 e432df64… for older [PATCH]
  evidence). The /tmp
  copies remain valid but ephemeral. Provenance ritual before tagging [RAW-ROM]/[PATCH]:
  `<repo-root>/tools/dump-manifest.sh --check`. Mirror-region facts are [PROBE✓]-only (no dump covers
  the mirror). capstone-M68K mis-decodes `fe1f`-style words — use `<repo-root>/tools/m68k-dis.py`
  (boundary-splits A/F-line + 0x0fff words); PPC is BE.

## Constants (probe-ready absolutes)

ECB=0x68fff000 · MMCB=0x68fff400 · **forge** KDP=0x68ffe000 ([KDP+X] = 0x68ffeXXX… compute);
**live (per-context) KDP=0x1fdfe000** — per-context SDR1/KDP: forge SDR1=0x69000000/KDP=0x68ffe000,
live/supervisor SDR1=0x1fe00000/KDP=0x1fdfe000 ·
**NK PIC descriptor=0x68ffefd0** (KDP+0xFD0, 0x30 bytes before ECB — ROM interrupt dispatch
reads this to identify sources: `+0x28`=pending-bits word, `+0x14`=ptr to level-indexed
source table; if `pending & table[level]` == 0, handler rte's source-less — this is the
VIA-IFR fix target, not VIA MMIO directly; confirmed by QEMU rig 5s probe, 2026-06-12) ·
XLM_KERNEL_DATA=0x2804 (Kernel Data Pointer; LIGHT path sets it = live KDP) ·
XLM_RUN_MODE=0x2810 · XLM_IRQ_NEST=0x2818 · ROMBase=0x50000000 · mirror emulator base
0x50460000 · DR dispatch table 0x50480000 (slot = base | opcode<<3) · entry-vector
table 0x5046e8c0 (16 slots) · NK primary 0x5031xxxx / staged +0x100000 · guest→host:
add NATMEM_OFFSET 0x400000000000. DR 68k register map: r8–r15=D0–D7, r16–r22=A0–A6,
r1=A7, r24=68k PC.

NK-published System exception entries (the `[KDP+0x360]` vector table): DEC 0x50313200
(`[KDP+0x384]`; injection resolves current `SPRG3+0x24`, including VecBaseIdle) · EXT 0x50314880 (`[KDP+0x374]`) ·
SC 0x50314ac0 (`[KDP+0x390]`; `sc` enters current `SPRG3+0x30` like the real 0xC00 stub, `NS_EXC_SC_VIA_SPRG3=0` restores this cell) · PROGRAM
0x50314700 (`[KDP+0x37c]`). Trampoline-staged globals: `[KDP+0xf2c]` = NK scheduler
TimebaseSpeed (tb-freq; the DEC-cadence fix, `f31d475e`) · `[KDP+0x1074]`=0x50480000 /
`[KDP+0x1078]`=0x50460000 = the Execute68k emulator pair (dispatch-table/emulator-code;
`34d3d441` — without them any host `Execute68k()` is a wild jump) · TM patch space
`TIME_MANAGER_PATCH_SPACE=0x2fd240` (ROM-offset; HLE TM trap population, `f808a7fb`).

### Address spaces & conversions (earned 2026-06-15 after 5× base/space mis-maps — USE `<repo-root>/tools/addr.py`)

The recurring bug: applying a base to an offset without confirming WHICH space it's in (the
byte looks "verified"; the *space+base* is wrong — e.g. ROM-dump offset `0x36e8c0` mis-read
as phys when `0x50000000+0x36e8c0` = ROM addr `0x5036e8c0`; the RAMBase=0 slip). The map:

| Space | Range / rule |
|---|---|
| **lowmem phys** | `[0, 0x10000000)` — NK staging (ROM copy ~`0x00c00000`, NK body ~`0x00f00000`), exc vectors. NOT RAM. |
| **mainRAM** | `RAM_BASE 0x10000000`, size `0x10000000` → `[0x10000000, 0x20000000)`. **NOT based at 0.** (HTAB at `0x1fe00000` is the in-RAM top, NOT "beyond RAM".) |
| **ROM window** | `ROMBase 0x50000000`, `[0x50000000, 0x50500000)`. A **dump-file offset N → ROM addr `0x50000000+N`** (this is the guest addr of ROM, **NOT a physical RAM address**). |
| **host** | `guest-phys + NATMEM 0x400000000000`. |
| **DBAT/SR window** | guest **VIRTUAL** (e.g. `0x68000000 → phys 0x00f00000`). **TRANSLATE via the live SR/BAT — do NOT just add a base.** |
| **dump offsets** | map to THAT dump's base: `NS_DUMP_ROM`→`0x50000000`; a RAM dump→`0x10000000`; lowmem→`0`. Checkpoint `ram.bin` covers `[RAM_BASE, +size)` only — NOT lowmem (the `NS_DUMP_LOWMEM` gap). |

**`<repo-root>/tools/addr.py <value> --from {va|phys|host|romoff|romaddr|dumpfile:PATH}`** prints the value in every
space + classifies the range, and FORCES you to name the source space. Run it for any non-trivial address
conversion rather than eyeballing a base add.

## Env-gate state (NS_NW_*, the ones that bite)

17 `NS_NW_*` gates live in-tree (census 2026-06-12 post-M8: the 16 of re-score #3 +
the standalone `NS_NW_IRQ_CONSUME`; full disposition in the archived re-score #3 +
M8 trigger-check note, `docs/archive/2026-06/planning/MACHINE-LAYER-PLAN-history.md`).
The ones whose default you must know:

- **Default-ON (newworld)**: `NS_NW_TM_TRAPS` (HLE TM trap population — flipping it OFF
  re-introduces SysError-12), `NS_NW_MM_SWITCH`/`NS_NW_MM_POOL`, `NS_NW_SC_SURFACE`,
  `NS_NW_FE1F_SURFACE`, `NS_NW_DR_R0_INVARIANT`, **and the M7 cluster (`81d60cc1`):
  `NS_NW_EE_RISER` + `NS_NW_DEC_PUBLISHED` + `NS_NW_HOST_IRQ`** (the host
  once-per-assert-edge EXT latch). All explicit-"0" opt-out. **Supported configs are
  all-ON (default) and all-OFF; partial cluster opt-outs are diagnostic-only and
  unvalidated** (riser-off-alone / published-off-alone are known-broken intermediates).
- **Default-OFF/HELD**: `NS_NW_PIC` — joins the **env-on test cluster** (`NS_NW_PIC=1`
  adds the B-2 level staging: IACK/vector/level, so the NK post writes level|0x8000).
  Its default flip awaits real guest MPIC init + the tripwire per-source split
  (criteria in the DIAGNOSTICS M7 section and its follow-on row).
- **Default-OFF, standalone 17th gate**: `NS_NW_IRQ_CONSUME` (M8, ships gated-off-green;
  explicit-"1" opt-in, NS_NW_PIC polarity) — the deferred EE-edge latch + Q-C3 staging
  detour + 60 Hz backstop + MODE_EMUL_OP fence. Riser-conditional (consume-on +
  riser-off is inert by construction). **Retirement criterion: fold-into-cluster is
  MANDATORY at its future flip**; prerequisites = the VIA-IFR surface + the SC#1=0x0d
  divergence explained-or-fixed (DIAGNOSTICS M8 section).

### Live resize caller-world crash ([#2814](https://github.com/khawkins98/NewSheep/issues/2814), 2026-11-02)

On the universal 9.2.2 installer, v02.28 ROM, guest VM declined and native NVRAM
OFF, current main also faulted immediately after the generated driver reopened a
host-requested mode. This precedes the historical EndConfigureDisplays queue wall
below. ROM `5008cd0a..0e` follows `(A5)` twice and reads a word at `A0+6`; the
zero-initialized host Toolbox register block supplied A5=0 and reached host arena
address `0x4400456e7478` (guest `0x456e7478`).

The repair passes the actual EmulOp caller's A5 to Begin, Set, deferred End and
stub disposal. It changes the call ABI, not guest globals, queue state or mode
results. `NS_DM_CALLER_A5=0` is the diagnostic rollback to the zero-A5 call;
unset/default preserves the caller world. C/T/C/T on one binary reproduced the
fault in both rollback controls; each default treatment completed four classic
mode transitions and authentic shutdown. Retained registrations, original logs,
VNC frames and guest UI snapshots:
`/Users/Shared/macemu/dumps/pr2814-investigation/ctct-main/`.

Ordinary Follow Window Size is refused after validated native ATI takeover,
even with a stale true pref or `NS_DYNAMIC_RESIZE=1`. Its generated mode IDs are
not the native NDRV's namespace. Read-only ATI enumeration and explicit diagnostic
one-shots keep their separate admission; caller-A5 preservation alone does not
qualify an ATI mode ID or establish ATI widescreen support.

### Dynamic-resize Display Manager queue wall (resolved 2026-08-11)

A merged-main SiliconSheep `console-interaction` rerun against fresh APFS clones of
Fresh Dogfood reproduces a guest-side wedge after a host-requested native-display
mode switch. The measured sequence is:

```
[RESIZE] driver stage=mode-reopened 1152x768
[RESIZE] stage=end-configure selector=0x0207 state=...
[VNC] full repaint after framebuffer (re)create: 1152x768
```

`stage=end-return` and `guest now` never follow. Raw VNC remains on the guest's
purple checkerboard gray-screen fill, and an authentic power-key shutdown is not
serviced within 45 seconds. A three-second host `sample` shows the PPC thread
actively inside `service_dynamic_mode -> call_dm_one_long -> Execute68k`, fetching
guest code around `0x501d6e3c`; it is not waiting on an SDL or libvncserver mutex.

Three [#821](https://github.com/khawkins98/NewSheep/issues/821)-adjacent cursor/VNC variants are **VERIFIED NULLS** and were removed:
publishing cursor position on the presenter, limiting SDL cursor damage to ATI
scanout, and suppressing the new VNC client wake on native scanout. Do not return
to host cursor synchronization without evidence that moves the guest PC. The next
discriminator was the guest wait at `0x501d6e3c` versus the previously successful
[#632](https://github.com/khawkins98/NewSheep/issues/632) path. No-forge: the host requested only a viewport; the guest authored the
mode, checkerboard, and wait state.

Refinement: this is PowerPC code, not a 68K trap. `0xa81f0010` at
`0x501d6e24` is `lha r0,0x10(r31)`. The loop at `0x501d6e24..68` waits while
that signed halfword is `1`; it runs its progress callbacks only when the queue
record at `[r30+0x88]` equals FourCC `in Q`. The stuck record measured `!inQ`,
so the callbacks were skipped. One-shot flag and queue-state writes were
interventions only and did not release the call. Immediate Set completed two
switches in one arm but reproduced the same post-`mode-reopened` wait in later
arms, so Begin/End was not the whole cause.

The alternate `OP_CHECKLOAD` seam was removed because no resource load followed
the settled request. Two attempts to wrap the live `_WaitNextEvent` trap-table
entry both produced a Finder Type 10 bomb and were removed; Mixed Mode A-trap
dispatch cannot be replaced by an ordinary guest stub. The Console runner now
fails fast when its existing HOT-68K monitor reaches the documented
`0x50004dxx` SysError park instead of waiting for a `[READY]` that cannot occur.
No-forge: no guest-state intervention or WNE hook remains in the product path.

The earliest reproducible divergence was lifecycle ordering, not a missing
queue write. A restored Console could publish a resize before `[READY]`, while
Mac OS was still performing its own boot display configuration. After that was
blocked, a third transaction only 1.5 host seconds after the previous one still
reproduced the `DMEndConfigureDisplays` wait. Host time did not establish that
the guest scheduler responsible for deferred queue work had advanced.

The production repair therefore retains the newest settled request until two
measured boundaries hold: Finder has emitted its existing stable `[READY]`
marker, and 300 low-memory `Ticks` have advanced since the previous switch. The
300-tick value is deliberately five seconds at Mac OS's authentic 60 Hz rate:
it exceeds the reproduced 1.5-second failure interval and proves guest progress
rather than merely elapsed host time. Requests arriving during SheepStation's
750 ms guest-to-window fit suppression are rechecked after 800 ms, so the only
native event from a real user drag is not discarded.

The packaged gate now requires every sweep step to change the intrinsic RFB
framebuffer; the former predicate accepted an unchanged 1:1 canvas and could
claim four resizes after issuing only one transaction. The verified sweep is
`800x600 -> 1152x768 -> 1152x900 -> 800x600`: all four reached
`stage=end-return osErr=0` and `guest now`, followed by the downstream [#837](https://github.com/khawkins98/NewSheep/issues/837)
rubber-band workload. Two isolated timescale-1 runs passed: 73/74 changed frames,
maximum observed gaps of 134/101 ms, and 41 VNC motion events in each run.
**VERIFIED:** this repairs the
reproduced scheduling wall. **SUSPECTED:** the underlying guest implementation
is draining asynchronous Display Manager cleanup during the guarded interval;
we have not assigned an unmeasured queue producer.

QEMU's pinned `qemu_vga.ndrv` is the driver/ABI oracle: it confirms guest-owned
mode enumeration and `cscSwitchMode`, but it has no host-initiated resize
producer. It therefore cannot specify this host-request scheduling seam. The
repair changes no mode, queue record, completion flag, or guest framebuffer.
**NO-FORGE:** the host retains only a viewport request; Mac OS Display Manager
and the existing driver remain the sole authors of the transaction and mode.

The [#837](https://github.com/khawkins98/NewSheep/issues/837) merged-main completion run exposed one remaining intermittent case: even after the
five-second *between-transaction* cooldown, a synchronous `DMEndConfigureDisplays` could freeze
immediately after `DMSetDisplayMode` reopened 800x600. Gating on a currently Finder-owned idle and
yielding for only one advancing Tick both reproduced the same wait and were rejected. Production
now preserves the real Begin Handle and system-heap call stub, returns to Mac OS after Set, and
issues authentic End after 300 additional guest Ticks. The 300-Tick value is the same measured
five-second scheduler envelope above; the new focused run completed all four End calls, continued
through 40 changed frames and 41 VNC motion events during the workload, then acknowledged authentic
Cuda POWERDOWN and `[DUMP-DONE]`. `ss-trajdiff.py` remained **UNDETERMINED** because the checked-in
oracle ladder is stale/pre-mount and QEMU has no host-resize producer; no oracle result is claimed.
**NO-FORGE:** the host delays a public API call but writes no guest queue record, completion flag,
mode, framebuffer, shutdown state, or dump marker.

### Rage128Ps selected final-writer join

`NS_M18_RAGE128PS_SELECTED_SINK=1` is a default-off, read-only diagnostic for the exact
`1002:5046 / ATY,Rage128Ps` Finder-fragment frontier. Use it with
`NS_M18_R100_PIXMAP_HANDOFF=1`, `NS_RAGE128_REPAINT_LEDGER=1`, an authenticated
`NS_M18_ATI_WATCH_MANIFEST`, and TraceDB coverage of the APER1 scanout. It retains only the three
measured aligned fragment cells, conserves every converter store, and selects a final writer only
when the immutable manifest value has one exact store with no later overlapping write before the
manifest scan head.

Caller returns require the exact relocated QuickDraw/BlueBox owner, the linked call to its
five-word owner-tail TVector glue, a live TVector/CTR target equal to the converter entry, and the
same token's restored caller SP. `[RAGE128PS-SELECTED-SINK-GROUP]` explains zero/ambiguous group
selection; the final summary keeps sink, full 50-byte PixMap/backing, and authenticated producer
validity separate. An `INVALID`, `PIXMAP-INVALID`, or `PRODUCER-INVALID` line is a result, not
permission to infer an offset. The probe writes no guest state.

### Rage128Ps paint-packet / MainDevice PixMap owner join

`NS_M18_RAGE128PS_PACKET_PIXMAP_OWNER=1` is a default-off, read-only diagnostic for the exact
five-word `0x00dddddd`, `(121,94)-(518,97)` paint authenticated by [#966](https://github.com/khawkins98/NewSheep/issues/966). It requires the exact
Rage128Ps identity, apertures, and `NS_M18_ATI_PM4_2D=1`. The game census forwards the flag only
as an explicit child overlay.

On each exact accepted packet, `[RAGE128PS-PACKET-PIXMAP]` follows the guest-published low-memory
`MainDevice` handle through `GDevice.gdPMap` to a 50-byte-range-validated classic PixMap. It
independently derives the packet destination from guest-authored `DEFAULT_OFFSET/PITCH` and
xRGB8888 datatype, then requires exact base, masked rowBytes, rectangle containment, and direct-RGB
`pixelType/pixelSize/cmpCount/cmpSize`. The summary is `relation=VALID` only when the callback and
accepted-paint controls fire, every target has a valid chain and exact surface/format match, and
one stable PixMap object owns all occurrences. Any zero, broken chain, mismatch, identity/config
failure, or owner change remains `INVALID`. The observer does not alter packet admission, PM4
state, handles, PixMaps, VRAM, or presentation.

### Post-[#1036](https://github.com/khawkins98/NewSheep/issues/1036) game-frontier recipes

The boundary observer from [#1036](https://github.com/khawkins98/NewSheep/issues/1036) is default-on and should normally be left alone. Its terminal
`[DR-*]` ledgers answer whether a supported PowerPC/NanoKernel/68k crossing committed, balanced,
or rejected fail closed. They do **not** identify an ATI primitive or explain an application-owned
fatal dialog. Add only the narrow observer that owns the current question.

#### Deus Ex: wrong visible point to its upstream producer

First choose one visibly wrong native 640x480 point from a retained training-world screenshot;
do not reuse the historical default point merely because it is convenient. Then run from the
repository root, using a free slot and the ordinary clone-isolated census:

```sh
make -C SheepShaver e2e-setup
NS_M18_RAGE128PS_FRAME_LIFECYCLE=1 \
NS_VNC_INPUT_TRACE=1 \
NS_M18_RAGE128PS_FRAME_REGION_POINT=320,95 \
NS_M18_RAGE128PS_FRAME_REGION_SELECT=transition \
SheepShaver/e2e/.venv/bin/python3 \
  SheepShaver/tools/diagnostics/ss-rage128ps-game-census.py deus-ex \
  --slot 2 --fast-iteration --deus-ex-menu-action=training \
  --stage-deus-ex-retail-assets --deus-ex-training-gameplay \
  --artifact-dir SheepShaver/e2e/artifacts/deus-frame-region-example
```

Replace `320,95`, the slot, and artifact directory; never reuse an artifact directory or writable
image. `transition` selects a primitive that changed the point during the exact writer interval;
`newest` instead selects the newest covering primitive and is useful only when that is the stated
question. The startup `[ATI-FRAME-REGION]` line must echo the requested point and
`valid=1 select_valid=1`. Interpret `RAGE128PS_FRAME_REGION_WINDOW` only inside the same
`RAGE128PS_FRAME_UNIQUE_EXACT` receipt. Require `measured=1`, `window_complete=1`, a nonzero
candidate population, exact packet/raster identity, and the independently valid terminal frame
lifecycle. The row then joins the point's actual writer to vertex state, sampled texture bytes,
upload provenance, combine/output values, and the copied value. A missing, ambiguous, overflowed,
mutated, or incomplete window is **INCONCLUSIVE**, never a plausible zero.

**NO-FORGE:** a changing screenshot, delivered movement key, covering scissor, latest primitive,
or nonzero texture hash does not establish that this primitive wrote the selected point or that its
pixels are correct. Do not alter guest VRAM, texture storage, geometry, packet state, or receipt
identity to make the join succeed. Repair only a producer named by a complete exact receipt, then
repeat the same workload with an independent visible result.

#### Sacrifice: bounded pre-3D fatal frontier

Use the dedicated census mode rather than a broad instruction/MMIO trace:

```sh
make -C SheepShaver e2e-setup
NS_LIFECYCLE_SLOT=3 make -C SheepShaver sacrifice-fatal-frontier-gate
```

This mode preserves the clone, ROM/NDRV identity, Finder, launch, and UI positive controls. It
requires the same-run Sacrifice modal APP event, then binds a nonce-fresh active front dialog and
its one enabled default `Sorry!` button to the exact stable RGB fingerprint of the measured
static-text rectangle. Backend A reports that parameterized item as blank and the window as
modeless; when semantic text is available it must still equal `A Fatal Error has occured,.` and
`Please report this to MacPlay.` exactly. The retail typo and punctuation are part of the identity,
not text to correct. It writes the screenshot and nonce-paired UI as `03-sacrifice-fatal.png` and
`03-sacrifice-fatal-ui.json`, requires a nonzero PM4
launch control while opcode `0x25`, target/triangle/primitive 3D activity, and malformed packets
remain exactly zero, returns to Finder, and shuts down authentically before inspecting the private
clone. The read-only post-unmount extraction checks exact colon paths `:Sacrifice:error.err`,
`:Sacrifice:gllog.txt`, and `:Sacrifice:Sacrifice Prefs`; present files become
`sacrifice-error.err`, `sacrifice-gllog.txt`, and `sacrifice-prefs`, while presence, absence, size,
hash, and errors remain explicit in `sacrifice-fatal-files.json`. It also retains a pre/post
catalog of the volume root and `:Sacrifice:` tree so an unexpected new or changed file is visible
even when none of the three named candidates exists.

Finder navigation authenticates the installed parent chain `Desktop -> E2E Games -> Sacrifice`
with fresh APP and UI-dump state at every step. A mounted installer window also named `Sacrifice`
cannot satisfy that chain. Recovery closes only a freshly proven, non-dialog Finder window and
never acknowledges an unknown alert; stacked wrong windows are closed and re-proven one at a
time. Because the Rage128 hardware-cursor path can accept clicks without moving the visible guest
cursor, fatal dismissal uses Return only after revalidating the nonce, exact RGB fingerprint, and
unique enabled/default `Sorry!` control. Four settled front-app observations away from Sacrifice
must follow; a transient Finder sample does not count as exit.

Require `RAGE128PS_SACRIFICE_FATAL_UI ... pass=1`,
`RAGE128PS_SACRIFICE_PRE3D ... pass=1`, the catalog-diff result, every
`RAGE128PS_SACRIFICE_FATAL_FILE` disposition, the aggregate
`RAGE128PS_SACRIFICE_FATAL_FILES ... pass=1`, and the lifecycle/clean-shutdown verdict before
interpreting absence. The source baseline has no obvious crash/log file, so `status=absent` for a
named candidate is a measured negative only when the catalog and clean unmount also qualify; it
is not evidence that the application emitted no other state. Compare repeated exact-family runs
by semantic event/order and owned file content, not by run-local heap addresses. If the fatal
dialog is not authenticated or any evidence owner has ambiguity, overflow, or liveness loss,
report **INCONCLUSIVE** and fix the observation boundary before adding a treatment.

Set `NS_SACRIFICE_VM_DECISION=1` only when the exact startup decision is the question. The
default-off observer recognizes the installed PEF by four image-relative instruction signatures
and joins `FileMappingAvailable()` entry, its caller's exact Boolean consumer, `ErrorMessageBox`,
and `ERRORMGR::Error` across both interpreter and AArch64 JIT execution. The terminal
`[SACRIFICE-VM-DECISION]` row must report one call, one consumer, `result=0 false=1`,
`reason=vm-prerequisite`, four ordered events, and `integrity=PASS`; any alternate image base,
signature drift, repeated decision, missing event, ambiguity, or overflow is **INCONCLUSIVE**.
The observer reads the Boolean and at most 96 bytes of the already-proven reason argument. It
does not enable Virtual Memory, change the Gestalt result, alter a branch, or write guest memory.

The retail CD can auto-open one or more Finder windows also titled `Sacrifice` after `[READY]`.
The lifecycle harness waits for that optical window, drains only authenticated non-dialog Finder
windows, and requires a stable Desktop dwell before opening `E2E Games`. The installed folder's
exact WindowPtr is then rechecked immediately before Command-O, so an optical replacement cannot
turn selected `EULA.htm` or installer content into a game-launch result.

**NO-FORGE:** Sacrifice currently reaches this dialog before any opcode `0x25` 3D submission.
Therefore the fatal is an application/startup frontier, not evidence of a failed 3D packet, a
license to synthesize one, or permission to suppress the dialog, force a return code, advance
package state, call `_ExitToShell`, return Finder, or manufacture shutdown. The [#1036](https://github.com/khawkins98/NewSheep/issues/1036) transition
ledgers may rule a supported boundary route in or out; they do not convert this application error
into a boundary defect.

### Rage128Ps full-IB and HOSTDATA disposition telemetry

The Rage 128 PM4 summary now distinguishes admitted-buffer extent, malformed
structure, primitive storage, and opcode-`0x94` HOSTDATA disposition. This was
added after a Linux 4,096-dword submission limit incorrectly rejected Apple's
valid 8,202-dword `0xe0089400` packet; do not restore that software ABI ceiling
as a hardware limit.

- `pm4_ib={high:...,hist:[...],dropped:...}` reports the largest admitted IB,
  a bounded size histogram, and telemetry-only histogram overflow. `dropped`
  here is histogram accounting, not discarded command words.
- `malformed_reasons={invalid_size:...,wrap:...,packet:...}` and
  `first_packet_overrun=...` separate unsafe declared sizes, address wrap, and
  incomplete packets. A zero aggregate is meaningful only with positive PM4
  launch/header/opcode controls.
- `prim3d_storage={overflow:...,dropped:...,alloc:...}` remains the independent
  primitive-retention contract; do not conflate it with malformed IBs.
- `hostdata2d=accepted/rejected(sink)` reports opcode-`0x94` upload disposition.
  `hostdata_state=seen/last_gui_master_cntl` proves authored draw state fired.
  `hostdata_reasons={layout,state,gui,geometry,read,sink}` attributes every
  rejection without treating an unsupported layout as missing traffic.

These counters are observers, not repairs. They never supply a missing guest
descriptor, clamp a valid Apple packet to a Linux ABI limit, or substitute host
pixels. In run `20260810-103948.31327`, 3,115 accepted HOSTDATA uploads and zero
malformed/storage failures positively controlled the instrument while the
captured game frame remained black; that result moves diagnosis downstream but
does not select address, tiling, UV, combine, or depth as the cause.

### Rage128Ps texture sampling and exact upload join

`TEX-SAMPLE` reports the authored/derived sampling tuple only after a supported
draw reaches the texture seam. Distributed normalized U/V is a positive control
for coordinate flow, not proof that the addressed texel is correct. First and
power-of-two sample fields expose raw storage reads without substituting a value.

`TEX-REJECT` reports a draw that reached the seam but failed a named supported
contract. In run `20260810-111648`, all 310,215 such draws carried exact combine
`0x0418d040`; this is unsupported traffic, not a missing packet or malformed IB.

`tex_pair` joins the draw to HOSTDATA provenance. Its upload, paired, unpaired,
and superseded counters must balance before a sampled-zero claim is actionable.
The exact-base/mip overlap counters identify the live texture level without
inventing an offset. For run `20260810-111648`, all 2,615 uploads paired, none
were unpaired or superseded, and all exact bases overlapped mip 7 for size
`0x03330777`. Payload hashes were nonzero over 8,192 bytes while raw sampled
texels remained zero. This positively identifies the next discriminator as the
tiled HOSTDATA-write versus texture-read storage invariant. The current
mode-mismatch counter is not yet semantically valid and must not be cited as a
cause.

The supported sampling contract uses the Rage 128's reverse image-to-register
assignment: physical packet slots stay in ascending `TEX_0_OFFSET` through
`TEX_10_OFFSET` order, while the largest image is selected from
`base_idx=size-min` and successive mip levels descend toward register zero.
This matches ATI/XFree86 Mesa 6.5.1 `r128UploadTexImages()` and Linux's
sequential emission of `tex_offset[0..10]`; it is not a reversed packet or
register order. Derivative LOD, bilinear/trilinear filtering, and combine
modulation are measured implementation contracts, not permission to
fill missing guest state. Run `20260810-110259` is the visual positive control:
after the RHW and join corrections it produced the first blue/noisy textured
polygon. Neither that polygon nor accepted primitive counts verify correct
texture color, tiling, gameplay, or 3D completion.

### `PRIM-REJECT` — Rage128Ps primitive disposition ledger

`PRIM-REJECT` attributes every rejected primitive across 14 named reason
families. The family counts must sum exactly to the aggregate rejected count;
the separately reported `sink` count is a subset of rejected work. A missing
line is not a zero: require exact Ps identity, application, PM4/opcode traffic,
and a nonzero primitive disposition before interpreting it.

The admission contract consumes the selected entry from all 12 packet-authored
context slots. It fail-closes on unsupported topology, non-finite coordinates,
unsafe bounding boxes, unsupported combine/blend tuples, and invalid selected
mip storage. HOSTDATA application is atomic, so a rejected packet cannot leave
a partial upload that later masquerades as guest texture data. Supported
measured state is deliberately bounded to combine `0x040`/`0x043`, blend
`0x0054`/`0x0028`/`0x0031`, the 26-bit texture offset, and tiled validation for
the selected mip; do not widen it from an aggregate reject count.

Run `20260810-114930` is the positive-control example: zero accepted and
3,186,167 sink rejects exposed a false whole-array mode-1 sentinel check and
missing valid blend tuples. Both were host-side admission defects and were
fixed. Post-fix run `20260810-120334` reports
`accepted/rejected/sink=1016751/18819/9259`, 9,560 topology rejects, and zero
malformed packets. Its black screenshot and absence of `TEX-SAMPLE` do not name
a cause. Z enabled with LEQUAL makes depth pretest a candidate only; add a
positive-control depth ledger before treating it.

### Rage128Ps observation-only depth census

The depth census is read-only attribution. Interpret it only with the exact Ps
identity, application/PM4 traffic, a coherent visual positive control, and zero
malformed packets. It observes guest-authored context and storage; it never
clears Z, changes a compare function, supplies a stored value, forces a pass,
or bypasses depth.

Run `20260810-122243.75663` is the first positive control. Its coherent Deus Ex
loading screen is at
`rage128ps-deus-ex-w9ikj9c1/artifacts/03-game-census.png`. The exact per-fragment
depth row reports `covered/tested/rejected=1,168,277,186`, `passed/written=0`,
and all observed stored values zero. This observation-only arm did not emit a
clear-executor packet-admission count: 1.168 billion is a fragment count, never
a packet count. The generic sample is
`c0069a00/12f033da/8a016000/00000000/01df027f/ffffffff/00000000/028001e0`;
paint-multi reports `total=10114`, `c006/8`, `other=9849`, `c003/5`, and
`default=265`. Keep these in emitter form unless the corresponding schema
defines a stronger interpretation.

The authoritative SDG/RRG-backed decode is a full-screen clipped explicit tiled Z clear:
base `0x2c0000`, pitch 640, value `0xffff`. Its descriptor exactly matches the
live Z context. This verifies clear traffic and context provenance, not correct
clear storage, comparison, writes, texture reach, or rendering. Executor work
must remain pending until a rerun positively controls and conserves those
stages. Pre-cleanup counters/screenshots and shutdown-only faults are separate
evidence unless joined causally.

### Rage128Ps verified tiled depth execution

Run `20260810-123732.81552` is the execution positive control: exact Ps
identity, Deus Ex application, and PM4 traffic fired; malformed packets were
zero; the coherent Loading artifact is
`rage128ps-deus-ex-0g5yg_3x/artifacts/03-game-census.png`; and the run ended
`EXIT=0`.

The depth summary reports 938,089,608 covered/tested fragments, 932,893,990
passes, 5,195,618 fragment rejects, and 883,176,410 writes. Stored values classify as
zero 567, `0xffff` 813,770,018, and other 124,319,023. Depth clear reports
`enabled/accepted/excluded=1/5299/2915`; packet-exclusion reasons conserve exactly into
265 layout and 2,650 descriptor, with state, GUI, clip, color, rectangle, and
sink all zero. Paint-multi family census is `0/265/0/7949`.

This verifies the previously decoded full-screen clipped tiled clear at base
`0x2c0000`, pitch 640, value `0xffff`, within the bounded supported contract.
It does not verify every depth mode or general gameplay. `TEX-SAMPLE` now fires,
but all 23 bounded exemplars are raw zero, so texture storage/addressing remains
the next discriminator. A nonzero depth census must not be used as a substitute
for joining an accepted upload byte to the selected mip and sampled byte.

Keep rendering evidence captured before cleanup separate from a shutdown-only
fault. This run's clean `EXIT=0` is the control; a later teardown crash would
need its own causal evidence.

### Rage128Ps optimized depth/tile verification

Run `20260810-124537.85600` positively controls the atomic tile fast path with
exact Ps identity, Deus Ex application, PM4 traffic, `malformed=0`, `gart=0`,
and `EXIT=0`. Its artifact
`rage128ps-deus-ex-69m6erk0/artifacts/03-game-census.png` shows a black 3D frame
and game cursor after progressing beyond Loading.

The exact counters are covered/tested `1001280679/1001280678`, pass/reject
`996171795/5108883`, fragment writes `940871665`, and stored
zero/`ffff`/other `0/867649946/133630732`. Depth clear reports
`enabled/accepted/excluded=1/5651/3091`; layout 265 plus descriptor 2,826
conserves all exclusions, and every other reason is zero. Paint-multi family is
`0/265/0/8477`. Associated validation is 953 focused checks, passing cap gates,
passing fast build, and JIT `score=100`.

The 32-sample bounded texture ledger has one nonzero raw exemplar:
`draw=64 mip=4/3 raw=ffffffff`; the remaining 31 are zero. Historical Mesa is
the selector oracle: physical packet slots remain in ascending
`TEX_0_OFFSET..TEX_10_OFFSET` order, while reverse image-to-register assignment
places the base-128 map at `TEX7`. Do not reverse packet emission or flip the
selector based on the black sink.

Interpretation corrections: the earlier 1.168-billion value counts fragment
tests, not clear packets; opcode `0x9a` is SDG `CNTL_PAINT_MULTI`, while uploads
use `0x94`. Additional multi-mode decoding is pending authentic tuples and must
remain fail-closed until then. Neither a nonzero sample nor high fragment counts
verify correct texture addressing, color, gameplay, or complete 3D.

### Rage128Ps variable HOSTDATA and texture provenance

The opcode-`0x94` family census is observation-only. A packet becomes an
executor candidate only when its decoded surface and payload contract are
valid; execution additionally requires a later guest-authored `TEX` value that
chronologically identifies the same surface. Packet length is not sufficient.
Run `20260810-132418.20797` identified 522-word/32-linear and
2,058-word/64-tiled candidates, while 42- and 138-word families failed the
candidate predicate. Only the 64 base `0x002b4e00` was later observed in
`TEX6`, so only that exact family was admitted; 32 remains read-only telemetry.

Run `20260810-133548.25973` positively controls the strict arm:
`ready/identity/app=1/1/1`, Type-3 `25:1321784,94:1112`, `malformed=0`, clean
exit, and a conserved 64-family ledger of `total/accepted/rejected=1/1/0`.
Upload provenance reports 1,003 nonzero sources, zero immediate-readback hash
mismatches, joined/nojoin samples `4/124`, and nonzero/zero/OOB surfaces
`1/31/0`. Draw 1,048,576 mip 6 reads four nonzero texels at `0xc02b4e00`; every
tap joins sequence 1 with identical source and readback hashes.

This verifies authentic upload storage reaching sampling for one exact
64-tiled family. The owner's two visible animated-object frames are a separate
positive control; a later black harness-final capture means stable
presentation, correct texture color, and gameplay are not verified. Before
admitting 522-word or any lower-mip family, add and satisfy a chronological
candidate-to-future-`TEX` join.

Counter domains must remain explicit: `[ATI-DEPTH]` counts per-fragment
covered/tested/pass/reject/write activity; `depthclear` counts admitted or
excluded `PAINT_MULTI` packets. Never compare or summarize one as the other.
No observer or executor may synthesize a guest packet, surface relation,
texture base, payload byte, hash, register, texel, depth outcome, or pixel.
## Rage128Ps c208 chronology and bounded execution

The c208 observer/executor is fail-closed: packet size alone never authorizes a
write. A candidate must retain its complete nonzero packet payload and later
join, in chronological order, a guest-authored texture surface. Use the c808
family as a positive control, but do not pin either family to one absolute VRAM
base because the guest allocator relocates them.

Run `20260810-140043.52551` is an **invalid observer arm**. A dimension decoder
marked every draw invalid and c808 had relocated; no result from that run
licenses treatment. Corrected run `20260810-140904.64889` retained 17 c208
candidates and 17 distinct bases, with complete/nonzero/read-fail payload
counts `17/17/0`, no overwrite/drop, conserved draw counts
`1450736/152629/1298107` for seen/eligible/excluded, and conserved chronology
`27608/125021/0/0` for joined/no-preceding/invalid/ambiguous. Future and
superseded joins are zero; c808's relocated-base positive control is `1/1`.

Bounded executor run `20260810-141833.86162` reports Type-3
`{25:2502122,94:2455}`, `malformed=0`, HOSTDATA32 `17/17/0`, HOSTDATA64
`1/1/0`, and 2,362 nonzero-source uploads with zero readback mismatch. Sampling
provenance is joined/nojoin `76/24` and surface nonzero/zero/OOB `19/6/0`;
c208 joins 51,615 draws across 17 bases without invalid, ambiguous, or future
joins. This verifies bounded storage-to-sample reach, not correct presentation.
The final artifact is a white empty Deus Ex window, so stable gameplay and app
liveness remain open even though burst captures show loading transitions.

The immediate next observer is a roughly 1 Hz time-series join of PM4/
opcode-`0x25`/accepted counts, 3D target generation/hash, subsequent
`COPY_BLIT` source/destination/sequence, and visible scanout hash/front-buffer
identity. It must attribute the white window to application submission, 3D
sink, backbuffer copy, or scanout before expanding texture execution. Guest
clock progress near 60 Hz, clean exit, and healthy PM4/IRQ rule against a
VM-global stall but do not distinguish an app-task stall from presentation
loss. After presentation is healthy, observe the exact 138-/42-word family for
physical TEX4/TEX3 and require complete payload, future guest-authored base,
conserved chronology, and a positive control before execution. Keep `[ATI-DEPTH]`
per-fragment counts distinct from per-packet HOSTDATA/depth-clear counts.
No guest command, address, byte, register, sample, fragment result, or pixel may
be generated to make a join pass.

### Rage128Ps dynamic-target presentation ledger

Use the presentation ledger only with exact Ps identity, application, PM4, and
\`malformed=0\` positive controls. It decodes the packet-authored 3D target,
classifies accepted \`COPY_BLIT\` source and destination surfaces, retains
time-series target hashes/counter deltas, and can arm one full-surface
before/after capture. It observes and compares guest VRAM; it does not synthesize
a copy and it does not certify SDL or VNC publication.

Canonical run \`20260810-144419.13414\` reports dynamic-target
valid/count/generation \`1/1317747/1317747\`. Packed target \`0x0a01ad00\`
decodes to base \`0x0035a000\`, pitch 640, 16 bpp, 640x480. Accepted copies are
2,571; source exact/all-other and destination exact/all-other are \`2571/0\`
and \`2571/0\`, both ledgers conserve, and all 2,571 copies are page flips.
Across 104 retained intervals, opcode-\`0x25\`, accepted-render, and
target-generation deltas remain nonzero and target hashes change.

The armed capture reports \`attempted/valid/nonvacuous/row_equal=1/1/1/1\`,
source-before hash \`10707989204939307016\`, destination-before hash
\`7595923466967641811\`, destination-after equal to source, 22,692 changed
16-bit units, and 480/480 equal rows. This verifies the dynamic target was
copied to the guest front buffer and rules out submission quiescence, a stable
target sink, and a missing/wrong backbuffer copy at that point. It does not
prove the downstream SDL/VNC frame.

Interpret units literally: target generation counts observations, copy/pageflip
counts are packets, changed units are 16-bit storage cells, and hashes cover the
complete 640x480x16 surfaces. Owner-visible animation and responsive menu
geometry are visual controls; the cause of missing menu text/textures remains
**SUSPECTED**.

Before lower-mip work, census the primitive sink. Run `20260810-144419.13414`
rejects conserve as `237459 = topology 11299 + sink 226160`. A bounded audit
attributes roughly 98.98-99.49% of sink candidates to texture control
`0x01030080`, filter `0/0`, with combine `0x0418d040`/`0x043` already allowed.
The filter `5/5` gate rejects before sampling, so an upload change cannot repair
those draws. Emit and conserve the exact 14 primitive reasons at exit, split
texture-state address/filter/combine/both, and correlate with device sink.
Determine filter-`0/0` semantics from the RRG/SDK before implementing them.
Only afterward return to 42-/138-word HOSTDATA using raw setup rings, TEX3/TEX4
chronology, and same-run c208/c808 controls. No observer may fabricate a packet,
address, surface relation, byte, hash, copy, or pixel.

### Activation owner and PC-relative JSR admission

`NS_M18_DR_STACK_TRANSITIONS=1` emits `[DR-ACTIVATION-OWNER-CENSUS]`, bounded
`[DR-ACTIVATION-OWNER-TUPLE]` aggregates, and illustrative
`[DR-ACTIVATION-OWNER-SAMPLE]` rows. The tuple histogram, not the 64-row sample,
owns conservation. `authority=none` describes the census evidence; the
`boundary_mutation=call/activation-pop` pair separately reports typed admission.

For the admitted v02.27 routes, distinguish 68k instruction leaders from the
DR prefetch cursor (leader+2). Leaders `5004219c` (`4eba ff22`) and `50042a2a`
(`4eba f694`) produce cursors `5004219e` and `50042a2c`; their continuations are
`500421a0` and `50042a2e`. Both statically resolve to target leader `500420c0`
(`4e56 0000`, `48e7 0700`), whose prefetch cursor is `500420c2`. The d70 hook
observes the source cursor before `addi r24,r24,2`; treating that cursor as an
instruction leader gives a false call identity. Admission additionally requires
the exact Exception68k parent, context incarnation, typed ISP claim, engine,
push, and successor. Prelude-only d70 observations are `alternate`, not errors.
An exact d70/d74/d78 grammar that cannot bind an `OrdinaryEpochEntry` because
the private epoch is stale is `untracked`, not rejected authority. Conservation
is `started = completed + alternate + untracked + true_rejected`; a lossless
census may contain untracked evidence, but PASS still requires zero true reject.

#### MixedMode resume-context evidence envelope

The exact-v02.27 observer now records, but does not authorize, the context-save
route beginning at `e14c`. The opening `e14c/e150/e154` save is followed by the
`e190..e1f0` dispatch prefix. A load at `e228` is **redispatch**, not completion:
it can continue through `e22c`, `e240/e244`, and the `e25c/e260/e274` save back
to `e154`, adding a cycle within the same envelope. The `e1f4/e1f8/e200/e204`
arm is the terminal route; `e204`, not `e228`, closes the envelope.

`[DR-MIXED-CONTEXT-EVIDENCE]` reports `started`, `terminal`, `redispatch`,
`cycles`, `wrong_order`, `wrong_opcode`, `engine_mismatch`,
`cell_mismatch`, explicit exclusions, context-receipt loss, and
`pending_shutdown`. The exact cell address and typed ContextBlock key/version
join are invariants; the cursor value is mutable. `[DR-MIXED-CONTEXT-TRANSFER]`
classifies before/after epoch, context, bank, StackRef, and parent changes rather
than rejecting them, because RunAlternateContext is meant to switch that state.
`[DR-MIXED-CONTEXT-EXCLUSION]` accounts for missing, untyped, zero-version, and
wrong-key joins. The verdict is evidence only: `authority=none
boundary_mutation=0 numeric_mint=0`. A numeric address is never converted into
authority, and a redispatch save/load cannot open an envelope or create a
BoundaryState frame.

`[DR-RAC-CHILD-LINEAGE]` reports the separate bounded authority bridge. In plain
terms, the emulator remembers the direct ContextBlock K save across the exact
slot-1 RunAlternateContext transaction, binds canonical parent P only when the
NanoKernel commits its matching typed save, and consumes K only after the
authenticated K-restore/K-save/P-restore/direct-restore order completes. K is a
scoped child: it never replaces canonical P, enters the general NK receipt
table, grants exception authority, changes guest state, or fabricates a return.
Overlap, wrong order/key/value/engine/incarnation/frame/generation, inactive
slot, poison, and shutdown all reject or drain it fail-closed.

The one-way form has one additional, exact producer and return rail. The
v02.27 full `SwitchContext` save executes `00f245a0 810e0004` (`lwz r8,4(r14)`),
`00f245a4 9106010c` (`stw r8,0x10c(r6)`), and `00f245a8 90460114`
(`stw r2,0x114(r6)`). Here `r6` is the outgoing ContextBlock; call `r14` only
the SwitchContext save-area pointer, because neither the static words nor the
live receipt establish it as KDP. The adjacent `a8` successor seals retirement
of the r1 store only for the unique active K child with exact engine, key,
version, and incarnation. Re-execution is accepted only as an exact storage
retry. Any intervening instruction, different operand, overlap, or unrelated
child rejects the pending receipt.

`[DR-RAC-SCHEDULER-SAVE]` reports `started/stored/sealed`, exact retries,
rejections and shutdown loss, followed by the first sealed key/value, engine,
child, direct-receipt version, and incarnation. `authority=scoped-input` means
the guest-written numeric value may be consumed by this one child; it does not
stage or commit BoundaryState, mint a StackRef, or change guest memory. The
fixed `boundary_stage=0 boundary_commit=0 numeric_mint=0
direct_boundary_mutation=0` fields make that limit explicit.

The compatibility-derived exact RFI then must transfer immediately to
`e1a0` with LR `e1a0`, followed by the same opening DR engine and K key.
`[DR-RAC-RFI-RETURN]` splits all observed RFIs into nested versus retained,
then reports joined, censored, replay, mismatch, pending, pre-load continuity,
and the direct/RFI/loaded r1 evidence. RFI authenticates only the route
(`authority=scoped-route-input`); `rfi_r1_numeric_mint=0` states that its r1 is
not the restored-value producer. The authoritative numeric input remains the
sealed scheduler store, and `e1a4` must load that exact value before the
existing PreserveFrame transaction can commit. `[DR-RAC-ONE-WAY-FIRST-FAILURE]`
is diagnostic-only first-failure context.

`[DR-RAC-RFI-CANDIDATE-CENSUS]` is the bounded decision census for the
scheduler-sealed child that previously reached `e1a4` without a retained RFI.
It records unique committed `{source,target,LR}` route tuples with first-sample
r1/child/version/incarnation context, and counts repeats only while that exact sealed child is active. The
known `00f24524 -> e1a0` route is its same-run liveness control. A distinct
source or target names a route to authenticate separately, never authority
itself; `authority=none boundary_stage=0 boundary_commit=0 receipt_mutation=0
numeric_mint=0` is load-bearing. Tuple overflow or a run without the positive
control makes a negative result inconclusive. No RFI PC, SRR0/LR/r1 value,
numeric ContextBlock address, or successful outcome can mint a StackRef,
owner, child identity, restored value, BoundaryState mutation, or completion.

The bounded `[DR-RAC-FIRST-CONTEXT-MISMATCH]` receipt and following
`[DR-RAC-FIRST-CONTEXT-MILESTONE]` rows preserve only the first rejected direct
join plus its last eight exact lineage milestones. They are
`authority=diagnostic-only`: use their PC/opcode, keys, versions, engine,
incarnation, step, and slot to investigate a reject, never to admit one.

VERIFIED default-off timescale-1 Heavy-Finder run `20260824-125526.43348`
reached Finder READY and `DUMP-DONE`, completed 7,341 typed terminal envelopes,
and conserved 7,341 child restore/save, parent restore, and direct consume transactions with
zero child rejects, ambiguity, overflow, or snapshot mismatch. One additional
child remained pending at shutdown, and the broader evidence census retained
one ContextBlock receipt loss plus 910,438 explicit exclusions. The sole live
direct `context_mismatch` is under diagnostic investigation. Therefore the
scoped producer is VERIFIED for the completed population, while the aggregate
census remains INCONCLUSIVE and the mismatch is not claimed closed. The exact
portable QEMU edge remains unavailable.

The ContextBlock-continuation hypothesis remains **REFUTED**: scoped K `+0xfc`
held native PC `0x500ef258`, not `e1a0`. The replacement is not a guessed
ContextBlock field: TraceDB writer run `20260824-144232.13545`
(`/tmp/rac-writers-jit.log`, `/tmp/rac-writers-interp.log`) identified the
full-SwitchContext store family. Discovery run `20260824-145737.33826`
provided the earlier 58/58 census. Final reviewed branch-tip run
`/tmp/ss-slots/slot0/runs/20260824-152726.72404/boot.log` reached READY at
136.7 seconds and `DUMP-DONE`: 14,899 children started/restored, 14,893
completed the balanced route, five completed the retained-RFI one-way route,
and one rejected fail closed. All five retained RFIs joined and loaded the
sealed value with zero mismatch, replay, censor, or pending receipt. Six scheduler
saves sealed; the extra scheduler-saved variant had no retained RFI and reached
`e1a4` with no active child (`child=-1`), so it gained no authority. This
verifies only the exact scheduler-save **plus retained-RFI** K route;
scheduler-save without retained RFI is the next unsupported variant. `00f1a6d0`, `00f26c20`,
`00f1497c`, broad scheduler traffic, generic context returns, and forced-
interpreter population remain excluded or INCONCLUSIVE; they gain no authority
from address or opcode similarity.

Historical `e1f4` resume-to-NULL evidence is an upstream refutation, not a
license for repair here: the unresolved CFM import overwrote the saved cursor
cell with zero, and the DR faithfully reloaded it. Do not add a zero guard,
synthesize a resume PC, or call that event a context-restore defect. The QEMU
corpus reaches `e1f4` but does not contain a complete comparable envelope.

#### HostReentry exclusion accounting

`[DR-HOST-REENTRY]` retains its entered/committed/exited accounting and now
names why a candidate cannot inherit typed authority: `epoch_invalid`,
`bank_unknown`, `bank_ref_unknown`, `stack_authority_missing`,
`stream_unknown`, `owner_mismatch`, `generation_mismatch`, `stack_mismatch`,
and `pending_shutdown`. These are fail-closed exclusions, not fallback
admission paths; they neither manufacture numeric authority nor mutate the
guest. An uncommitted staged transaction is aborted and counted at shutdown.

### A-line frame and return evidence

The same default-off observer also reports `[DR-EXCEPTION-VECTOR]` and
`[DR-EXCEPTION-LIFETIME]`. For the v02.27 A-line route, the latter's
`aline_slot` and `aline_rts` fields count the exact PPC-side sequence that
stores the handler/continuation slot and consumes its retained frame through the
ordinary RTS tail. A vector-10 row together with a completed A-line RTS is useful
evidence that this bounded frame-and-return route occurred.

Those rows are aggregate, evidence-only censuses. They do not attach an
`NS_M18_EXC_TRAP` r24 sample to the same event, establish that the selected 68k
handler fetched or retired an opcode, or make a missing vector/lifetime row a
no-event result. A specific SysError attribution still needs a transaction join
and an independently observed 68k instruction boundary.

Rollback remains exact and early: set `NS_M18_DR_STACK_TRANSITIONS` to
case-insensitive `0`, `off`, or `false` before JIT code generation to omit the
hooks and retain the original bytes. Interpret zero census population as
unmeasured route coverage, not proof that the route is absent or safe.

### Debug-only repair detector safety

With both confirmation features off, `NS_REPAIR_DEBUG=1` invokes the WindowList
detector with phase attribution explicitly disabled and returns immediately.
This path performs no repair-state or repair-phase transition and cannot reach
ADB input; enabling either confirmation feature preserves the existing detector
and confirmation behavior.

## NanoKernel KDP identity (`[NK-KDP]`)

`SheepShaver/src/include/nk_kdp_identity.h`. The NanoKernel finds its kernel-data page through
SPRG0, not SDR1, so SheepStation keeps a per-boot identity (KDP, kernel SDR1, generation)
established at the kernel's first SDR1 install, separate from the current translation context.
Each SDR1 write is classified by the kernel's own SPRG0. A same-KDP rewrite (`class=kernel`) and a
write before any identity print nothing; every other class prints one bounded line (rare classes
share 32 lines per boot; `foreign`, `kernel-return` and `escape` print their first 8 events, then
powers of two, with the count in `#n`):

| `class=` | Condition | Effect |
|---|---|---|
| `established` | first SDR1 whose derived KDP lies in RAM | identity = derived KDP (`source=first-sdr1`) |
| `foreign` | derived KDP differs, SPRG0 == identity KDP | identity kept; translation still follows the new HTAB |
| `kernel-return` | derived KDP == identity after a foreign write | back in the kernel's context |
| `relocated` | SPRG0 == the new derived KDP at the write | identity moves (`gen` +1); the EDP-frame fail-stop and alias re-point act as before |
| `relocated-late` | while a foreign SDR1 is current, SPRG0 later names *its* derived KDP (checked at the next SDR1 write, every canonical ISI/DSI preflight and every DEC delivery) | an `Init.s`-order install (SDR1 first, SPRG0 after) first seen as foreign is promoted; the same EDP-frame stop and alias re-point then apply |
| `provisional-follow` / `ambiguous-follow` | SPRG0 names neither (before / after SPRG0 corroboration) | identity follows SDR1 exactly as the pre-identity code did |

Read `identity_kdp=` for the identity and `live_kdp=` for what `ns_nk_live_kdp_base()` returned to
the consumers after the event (it also folds in `NS_M18_NK_KDP_LIVE` and the forge fallback). Virtual
PC 6.1 on `ea8e1934` showed foreign SDR1 `00be0000` and `class=kernel-return`.
A FlatPageList HLE consult under a foreign SDR1 prints
`[NK-KDP] HLE-REFUSED` and is refused (counted as `hle_refused`), and the WP3 trap/RFI arms do not
seal until the kernel context returns. Restart clears the identity. Snapshot restore prints
`[NK-KDP] SNAPSHOT identity_kdp= from=... published= sdr1= sprg0=` once: the snapshot's published
live KDP (`g_nw_live_kdp`, set once at the EXT publication) normally wins; when it and the restored
SDR1's derived KDP disagree, the restored SPRG0 picks (`from=` names which and why).

`NS_NK_KDP_FROM_SDR1=1` (A/B only) prints `[NK-KDP] ESCAPE` once and `class=escape ... (derived)`
rows, and restores the old rule: a foreign SDR1 again moves the KDP, trips
`wp3-edp-live-frame-changed` when the Stage 6 EDP redirect is armed, and makes the canonical
ISI/DSI routes reject (`reject=4`). Any value other than unset, `0` or `1` is refused with exit 2.
`NS_TEST_EDP_LIVE=<8 hex>` is opcode-harness only: it publishes a Stage 6 EDP frame so the
lane can reach that stop without a NanoKernel.

**Host-side reads under a foreign SDR1.** Scope: the S1a alias tail `[0x3000, 0x00c00000)` reached
through `vm.hpp` (`ns_xlate_host_tail`) and the direct callers of `ns_xlate_host_thread_pa` (RPC,
ui_introspect, disk-repair); host reads at or above `0x00c00000` still use the live map
(`pml_live_consult_ea`). With a known kernel map, even an initially kernel lookup pins
the pair and checks the captured SDR1 before architectural fallback. SRs and BATs
are sampled separately. If a snapshot supplies the kernel identity without a known
kernel SDR1, Mac host lookups fail closed until the kernel map returns. A late ISI
or DSI relocation requires a validated writable KDP page before publication. DEC
applies a pending relocation before publishing kernel state or mirroring IPL.
Under a foreign SDR1 each lookup is classified by thread:
`host-thread` (not inside `powerpc_cpu::execute`: the tick/60 Hz, RPC, disk-repair and redraw
threads) and `cpu-identified-reader` (a direct `ns_xlate_host_thread_pa` caller on the CPU thread
outside a DR=1 scope) decode Mac OS's FlatPageList against the identity's kernel SDR1 and KDP,
loaded as one atomic pair per lookup, and print a bounded `[NK-KDP] HOST-KERNEL-RESOLVE thread=<class> #n ea=
resolve= pa= kernel_sdr1= live_sdr1=` (counted per class). `cpu-dr1-handler` and `cpu-scope0` (the
generic accessor on the CPU thread with no DR=1 scope: DR=0 handlers, nested-execute suspension,
exception/delivery code) keep the live behaviour; `cpu-scope0` prints `[NK-KDP] HOST-LIVE-KEPT` and
still fail-stops `host-access-to-alias-tail` when the live map cannot resolve the address. The
kernel route skips the SR-based architectural walk (the kernel's segment registers are not saved
anywhere SheepStation can read, and the live ones are the foreign context's), so a BAT- or
HTAB-only Mac range stays unresolved (`-1`). The live need for this route is SUSPECTED: vpc12's
stop #2 (`000688d0`) came during the fatal dumps after stop #1. Separately, the interpreter's raw
fetch of an S1a-armed low PC no longer makes a discarded host read before the IR-keyed re-read: an
IR=0 fetch in the alias tail used to resolve its PHYSICAL address as a Mac logical one and
fail-stopped `host-access-to-alias-tail` under Virtual PC's SDR1 (vpc12, `00bdd514`).
`[XLATE] REPORT ... host_tail` therefore no longer counts those fetches. Lane:
`jit-test/run-host-tail-foreign.sh` (`make test-jit-host-tail-foreign`).

**Mac OS-specific surfaces not yet scoped to the kernel context** (follow-up; observation only):
the eagerly registered `forge-kdp-edp` aperture at `[0x68ff0000, +64 KiB)` and
`ns_xlate_upper_ram_fallback_admit` (flat-serves misses using Mac OS `VMLogicalPages`) print a
bounded `[NK-KDP] FOREIGN-FLAT what=forge-kdp-edp|upper-ram-fallback` when they serve under a
foreign SDR1 (blind to JIT accesses that hit an already-cached host page). The `fmc` flatmap census
(`ns_fmc_*`) pairs the Mac OS FlatPageList with the CURRENT HTAB and misclassifies pages under a
foreign SDR1, with no receipt. Two diagnostic readers that take SDR1 from the PML shadow
(`ppc-execute.cpp` forge-access contract check, `ppc-cpu.cpp` `NS_M18_BLUE_CTX=auto`) now get the
identity KDP where they previously got the forge base when the PML had not been notified.

**Limits.** Named risk (S4 disk `krnl 0`, recorded as relocating the KDP again): an `Init.s`-order
relocation is `foreign` until a checked seam sees SPRG0 follow; consumers in between read the old
KDP. "The kernel writes SDR1 once per boot" rests on ONE traced run (vpc11-sdr1: `v02.28` universal
9.2.2, 256 MiB, VM on, product medium; seq 56, `00f10604`, SDR1=`0fe0001f`). Stock boot, Restart
and snapshot restore on `19cebf4b` had no foreign routes. See the [Virtual PC
run](PPC-LE-MODE.md#guest-measurement). Restoring from a foreign context, other RAM sizes,
New Classic and other ROMs remain unmeasured. Lanes: `jit-test/run-nk-kdp-identity.sh`
(`make test-jit-nk-kdp-identity`), `src/machine/test_nk_kdp_identity.cpp`, and the source contract
`tools/test_nk_kdp_identity_wiring.py`.

## `NS_VM_PAGE_CENSUS` — walk the guest's own page tables at exit ([#1151](https://github.com/khawkins98/NewSheep/issues/1151), 2026-09-03)

**Default OFF. Read-only, atexit, fails closed.** `src/machine/vm_page_census.cpp` shipped portable
HTAB and NanoKernel-FlatPageList walkers plus a public `ns_vm_page_census_arm()` declaration with
**no definition**, so neither walker was reachable from a running emulator. This knob defines and
arms it. KDP is derived from SDR1 as `htaborg - 0x2000`; every row goes through the same physical
reader the softmmu walker uses, and a refusal prints as a refusal so a zero is never mistaken for a
measurement.

```
[VM-CENSUS HTAB] sdr1= htaborg= bytes= ptegs= valid_ptes= vsid0= secondary= distinct_frames=
                 min_frame= max_frame= read_failures=
[VM-CENSUS HTAB] kdp= created= deleted= created_minus_deleted= valid_ptes= match=YES|NO
[VM-CENSUS FPL]  flat_ptr= entries= resident= nonresident= nonres_inited= inhtab= direct=
                 decoded= modal_delta=D/N nonidentity_modal= nid_base0= nid_rambase= read_failures=
[VM-CENSUS FPL]  topk[i] delta= hits=
```

The `match=` field is the cross-check that matters: `valid_ptes` from an independent whole-table
walk against `HashTableCreateCount - HashTableDeleteCount` read from KDP. It has printed `YES` on
every arm measured so far (0, 69, 212, 2004, 2312, 2313 PTEs), which validates both instruments at
once. `decoded == resident` means no FlatPageList row failed closed.

## `NS_M18_HTAB_FAULT` — restore the HTAB-miss DSI edge ([#1151](https://github.com/khawkins98/NewSheep/issues/1151) advisor spike, 2026-09-02)

<!-- premise-waiver: 1151-MISSING-EDGE-IS-THE-WALL reason: this paragraph deliberately states the PRODUCTION DEFAULT behaviour, which is what the knob exists to change and is still accurate as written; the falsified part is the CAUSAL reading of it, corrected in the box immediately below, which records that the edge was restored and the park did not move in 11 runs. -->

**Default OFF. Diagnostic spike, not a fix.** Post `[NW-VM-SHADOW] INSTALLED`, the production
data-realm classifier admits any DR=1 span that is *not inside a non-identity DBAT* as V=P
(`pml_live_span_is_identity`), so an in-RAM access never consults the HTAB and an HTAB miss never
becomes a guest DSI — the NanoKernel's `PutPTE` (`KDP.NKInfo.HashTableCreateCount`, `KDP+0xe94`)
therefore never runs (`I1151-VM-FAULT-LOOP.md`). This knob swaps that predicate for
**BAT-covered identity** (`pml_live_span_is_bat_identity`: MSR[DR]=0, or a valid identity DBAT
with BEPI==BRPN and the right Vs/Vp bit covering every byte) plus the relocated ROM aperture
`[ROMBase, +ROM_SIZE)`; everything else is routed `VM_DATA_CANONICAL_SLOW`, whose HTAB walk raises
the architectural DSI on a miss.

> ⚠ **READ THE OUTCOME BEFORE YOU BUILD ON THIS.** The paragraph above describes the **production
> default**, which is accurate and still current. What it does not say, and what matters most: the
> edge **WAS restored in full** by this knob and **THE PARK DID NOT MOVE, 11 RUNS**. The missing
> HTAB-miss DSI edge is a **genuine fidelity defect** and is **NOT the mechanism of the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) wall**
> -- with the knob on, `PutPTE` runs and the boot parks anyway. Ledger row
> `1151-MISSING-EDGE-IS-THE-WALL` (FALSIFIED by implementation) and
> `docs/archive/2026-11/newworld-boot/I1151-MAKE-IT-FAULT.md`. A VM-OFF boot that reaches Finder also shows 0 PTEs
> (v02.24 x VM off x the 9.2.1 ATA disk), so "0 valid PTEs" is not a discriminator either. The
> shipping v02.28 x VM-declined x 9.2.2 arm shows 498 valid PTEs at exit ([#2847](https://github.com/khawkins98/NewSheep/issues/2847) E0, ledger
> `1151-ZERO-PTES-DISCRIMINATOR`), so do not read "VM off" as "empty HTAB".

| value | scope |
|---|---|
| `1` | non-arena PPC PCs only (interpreter builder `ppc_data_needs_canonical_dr1` + JIT builder `ppc_jit_canonical_scalar_realm`) |
| `2` | additionally the 68k DR arena (`0x68000000-0x68100000`): sets `VmDataRealmRequest.arena_walk_htab`, honoured after every emulator aperture (EMU low-mem, forge, IRP, shadow window, packed-ambiguity band) |
| `3` | additionally the **packed-ambiguity band** `[0x00f00000, 0x0fc00000)` (the System heap), which level 2 still hands to the [#1148](https://github.com/khawkins98/NewSheep/issues/1148) packed logical view and which is where ~93% of arena spans land. Inside the band the level-2 `arena_mmu32_enabled` precondition and the straddle `VM_DATA_FATAL` no longer apply: both guard the packed alias, which level 3 is not using. |
| `4` | additionally the **published VM shadow window**: drops the two arena `NsVmShadowUseEmu()` short-circuits so the walk, not the hand-built alias, answers for the window. This is a **subsumption test**, not a proposal — it is the only way to ask whether the architectural walk agrees with the shadow. |

`NS_M18_HTAB_FAULT_TRACE=N` prints the first N gate consults and prepared DSIs
(`[HTAB-FAULT-TRACE] consult-interp|consult-jit|dsi-loadstore|dsi-macro pc= ea= w= msr= a= b= c=`;
for a DSI `a`=DSISR, `b`=SPRG3 vector table, `c`=handler PC). Exit line:
`[HTAB-FAULT] armed=1 consulted=N rerouted=N dsi_prepared=N canonical_completed=N`
(`rerouted` = spans the legacy predicate would have served flat).
**Unarmed runs print it too** ([#1605](https://github.com/khawkins98/NewSheep/issues/1605)): the dump is registered at arming *or* at the first counted
event, and an unarmed run renders
`[HTAB-FAULT] armed=0 consulted=UNARMED rerouted=UNARMED dsi_prepared=N canonical_completed=N packed_rerouted=UNARMED (gate OFF|UNRESOLVED)`.
`dsi_prepared` and `canonical_completed` count on every run; the three `UNARMED` fields count only
when armed. Before [#1605](https://github.com/khawkins98/NewSheep/issues/1605) an unarmed run printed **no line**, and that absence was read as "no DSIs"
for a whole campaign while the guest took ~1,275/s ([#1603](https://github.com/khawkins98/NewSheep/issues/1603)). A run that never reaches a counted
event still prints nothing: that is an absence, not a zero. Read the kernel's own counter with
`NS_M18_PAGED_READ=0fdfee80:8` (v02.27 KDP at phys `0x0fdfe000`: `+0xe80` ExternalIntCount,
`+0xe8c` DecrementerIntCount, `+0xe94` HashTableCreateCount, `+0xe98` HashTableDeleteCount).

Measured on the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park (`heavy-finder-v0227`, `target-921-classic-hfs.dsk` COW clone, 150 s):
off → Create=0; `=1` → Create=9 (22 DSIs, 106 canonical completions, deterministic 2/2);
`=2` → Create=69 (140 DSIs, 713k completions, 28M consults), no crash, no `EXC-NK] FATAL`, ticks
identical to control. `=3` → Create **2004-2312** (4.0-4.6k DSIs, 3.5-4.1M completions, ~3.3M band
spans rerouted); `=4` differs from `=3` by ~500 spans and one PTE. **The park does not move on any
level** (ATA `read=829` on 11/11 runs across both write-ups). Full write-ups:
`docs/archive/2026-11/newworld-boot/I1151-MAKE-IT-FAULT.md` (levels 1-2) and
`docs/archive/2026-11/newworld-boot/I1151-PACKED-BAND-FAULT.md` (levels 3-4).

⚠⚠ **Arming this knob at ANY level changes the guest's interrupt regime.** On the park medium the
control arm shows `dec_expiries` ~15.8k / `irq_fired` ~26k, and every armed arm (levels 1-4) shows
`dec_expiries` ~0.4-1.0k / `irq_fired` ~215k — a ~36x drop and a ~8x rise, reproduced 5/5 here and
visible unremarked in the level-1/2 write-up's ExternalIntCount column. Any behavioural result taken
under this gate is taken under a perturbed interrupt regime; do not compare an armed arm's timing,
scheduling or interrupt counts against an unarmed control.

⚠ Not lane-blind: the consult sites live in the data path that BOTH post-publish lanes use
(interpreter `execute_loadstore` and the deopted legacy-JIT scalar helper), so a zero here is a
measurement only when `[HTAB-FAULT] ARMED` was printed — for `consulted`/`rerouted`; the unarmed
exit line prints those as `UNARMED` rather than `0`. Instruction fetch is untouched (the interp
ISI route already raises `TranslationMiss`; the post-publish JIT fetch route keeps its
`VM_INSTRUCTION_MAIN_RAM_MISS_DIRECT` shortcut — see the write-up).

### ⚠ `0x6806e8c0` hits are not DSI delivery ([#1603](https://github.com/khawkins98/NewSheep/issues/1603); the counter is branch-only)

**Where the instrument lives.** `NS_M18_ARENA_PAST_RAM_FAULT` and its exit counter
`exc_entry_interp{pc=6806e8c0 pre post}` exist only on the unmerged branches
`fix/1603-arena-past-ram-dsi` (PR [#1609](https://github.com/khawkins98/NewSheep/issues/1609)) and `diag/1603-fault-handoff` (PR [#1622](https://github.com/khawkins98/NewSheep/issues/1622)), not on `main`.
The caveat is recorded here anyway, because it applies to any PC-hit count at this address.

**The trap (VERIFIED, 2026-09-16).** `[KDP+0x648]` = `0x6806e8c0` is `LA_EmulatorKernelTrapTable`,
the emulator's KCall table and cold-entry target (`b 0x5036f900`, slot 0 = ReturnFromException).
It is not the emulator's exception entry. The NanoKernel delivers an emulator exception to
`ECB.ExceptionHandler` (`0x6806d440`) through `LetBlueHandleOwnException`. Ordinary traffic enters
`0x6806e8c0` all the time: `exc_entry_interp` read **459,515** and **462,803** on two arms whose
`probe_dsi` was 0. So a non-zero count proves nothing about delivery, and a pre-registered check such
as "`exc_entry_interp post ≥ probe_dsi post`" passes whether or not delivery happened.

**Use instead:** hits at `0x6806d440` together with a `LetBlueHandleOwnException` count, and the
format-`$B` frame's fault address. Arm: ROM 9.0.1 NewWorld v02.27 × VM on ×
`photoshop701-clean-benchmark-v2.dsk`. Record: `docs/newworld-boot/I1451-VM-FRONTIER-LOG.md` on
`diag/1603-fault-handoff`; address rows `0x6806e8c0`, `0x5036d440` in
[`addresses.tsv`](../../docs/newworld-boot/addresses.tsv). If [#1609](https://github.com/khawkins98/NewSheep/issues/1609) merges, carry this caveat into
that gate's `instruments.yaml` receipt.


## `NS_M18_JSR_LEDGER` — an ORDERED, single-event ledger for one 68k-PC window ([#1151](https://github.com/khawkins98/NewSheep/issues/1151), 2026-09-03)

**Use it when the question is "did THIS one call return?", not "how often".** Every other 68k
observer counts, and a counter cannot separate 5,663 returns from 5,662 plus one hang — a hung call
contributes at most +1 against a structural noise floor. This one answers from order and balance.

```
NS_M18_JSR_LEDGER=<lo>-<hi>[:<latchpc>]   hex; window of 68k PCs (r24 values) to record
NS_M18_JSR_LEDGER=1                        the #1151 default 0x5000ee58-0x5000eec8:0x5000ee90
NS_M18_JSR_LEDGER_WITNESS=<lo>-<hi>        second, count-only window (LIVENESS CONTROL)
NS_M18_JSR_LEDGER_SELFTEST=1               ring/dedup/latch self-test at arm time
```

At exit (`[JSR-LEDGER] @atexit`) it prints:

- **per-PC totals** for the window — raw `r24`, so the DR's **word+2** convention applies (while the
  DR executes the word at X, `r24` reads X+2). This is deliberately a *window*, not a point probe,
  so no `+2` assumption is baked into the gate. Balance between two sites in the same routine (a
  flag's set vs its clear; path entry vs `rte`) survives uniform under-sampling in a way an absolute
  count does not — read the balances, not the totals.
- **`LATCH first` / `LATCH last`** — A7, seq, block PC and time the first and last time `r24` equals
  `latchpc`.
- **`TAIL`** — the last in-window event and its **`GAP-TO-EXIT`**. A multi-second gap with a live
  witness is the single-event reading of "this code stopped"; a millisecond gap is "it was running
  when we killed it".
- **the guest stack** around the latched A7 (`pml_translate` + `vm_read_memory_4`, so it is correct
  under the three-gate paged-MMU config). ⚠ The latch fires on the FIRST match, so on a long run
  those longwords are recycled stack — a null result, not evidence. Point `latchpc` at something
  that fires late if you need this.
- **the last 256 in-window transitions, OLDEST FIRST**, with `seq r24 a7 bpc t dt`.

**Read the WITNESS line first.** `[JSR-LEDGER] WITNESS … events=N last=…s GAP-TO-EXIT=…` says
whether the hook was still seeing 68k execution while the primary window was quiet. Point it at a
68k PC known to run in the regime under test (the ROM tick PIH `0x5000bbb0-0x5000bbe0` is a good
default). **Without it, a silent primary window licenses nothing** — it is indistinguishable between
"the guest stopped running that code" and "the observer went blind".

**Lanes.** Three sites, all OUTSIDE the `ns_m18_block_observers_armed()` banks: the two legacy-JIT DR
dispatch hooks beside `probe68k_check`, **and** the interp-lane site beside `r24stream_emit`. The
interp site is **load-bearing**: on the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) VM-on park arm the legacy-JIT sites alone show the
`0x5000ee58-eec8` window going silent at `t=2.5 s` of a 178 s run — which is exactly the
"entered once, never returns" artifact that cost two lanes — while with the interp site the same
window runs to `t=177.8 s`. Declared in `SheepShaver/tools/diagnostics/lane-visibility.json`.

`NS_M18_JSR_LEDGER_SELFTEST=1` drives the **real** recorder with synthetic tuples and prints
`[JSR-LEDGER-SELFTEST] PASS (mask=0x0) …` in the boot log — that line is the proof the instrument is
linked AND invoked, which a passing unit test would not have given.

Verdict this shipped with: `docs/archive/2026-11/newworld-boot/I1151-JSR-RETURN-VERDICT.md`.

## `[TICK-HEALTH]` / `[RATE-HEALTH]` — does the host deliver our 60 Hz tick, and does the guest get CPU? ([#1151](https://github.com/khawkins98/NewSheep/issues/1151), 2026-09-03)

**Always on. No env var. Every run prints these at exit.** They exist because "was the host
busy during this run?" used to be recovered *archaeologically* — from `ps` snapshots and run
labels — and labels have been wrong (a lane recorded three runs labelled `-solo` that were not).

Two SheepShaver processes have private COW disks and separate address spaces, so they are
isolated in memory and on disk — but **not in time**. The guest's 60 Hz VBL, its `Ticks` rider,
the DEC re-kick and the host EXT drive are all produced by `tick_func()` in
`SheepShaver/src/Unix/main_unix.cpp`, an ordinary pthread sleeping to a deadline, and the CPU
thread runs free with no cycle accounting. Host scheduling pressure therefore reaches the guest.

### The two channels are DIFFERENT and are reported separately

| receipt | channel | what changes for the guest | domain |
|---|---|---|---|
| `[TICK-HEALTH]` | **jitter** | *when* the guest is interrupted | wake-ups of the 60 Hz tick thread vs its own intended deadline schedule |
| `[RATE-HEALTH]` | **rate** | *how much guest work happens between two interrupts* | PPC block dispatches per HOST second (diag region profiler, JIT + interp lanes; not chained blocks or [#2966](https://github.com/khawkins98/NewSheep/issues/2966) jump-cache hits) and process CPU-seconds per wall second |

Per [`docs/newworld-boot/I1151-TIMING-DONOR-STUDY.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-TIMING-DONOR-STUDY.md)
§4.2 the rate channel is likely the larger one, and **a dropped-tick counter reading a
comfortable zero is fully compatible with a guest being starved on the rate channel**. That is
why both print, always, side by side.

### Reading `[TICK-HEALTH]`

```
[TICK-HEALTH] tick60 late = 0 intervals late by > threshold  [witness tick-thread wake-ups observed = 2644]
[TICK-HEALTH] intended_us=16625 wake_ups=2644 span_s=43.942 observed_hz=60.147 nominal_hz=60.150
[TICK-HEALTH] lateness_us mean=1728.6 max=5349 p50<=1536 p90<=3584 p99<=4672 p999<=5184  (denominator=2644 wake-ups)
[TICK-HEALTH] over: >1ms=1740 >5ms=9 >16ms=0 >50ms=0 of 2644  early=0 resyncs=0 inhibited=0 injected_us=0
[NS_TICK_HEALTH] DEGENERATE THRESHOLD: all 2644 observations ... fell on ONE side of threshold 16000 ...
```

* `resyncs=N` is **the dropped-tick counter**. `tick_func` abandons its deadline schedule
  (`next = GetTicks_usec()`) whenever it falls more than one whole period behind. Before this
  instrument that was invisible: the reset made the *next* interval look perfect and the stall
  vanished from the record. A non-zero value prints an explicit WARNING line.
* Quantiles are histogram **bin upper bounds** — hence `<=`. Resolution is 64 us below 8.192 ms
  and power-of-two above, so a multi-second stall lands in a bin instead of saturating the top.
* The `DEGENERATE THRESHOLD` line is not a defect: it says every wake-up fell on one side of the
  16 ms classifier, so `LATE` is a NON-MEASUREMENT rather than a comfortable `0`. On a healthy
  host that is the expected rendering.

**Two domains ([#1938](https://github.com/khawkins98/NewSheep/issues/1938)).** Two more lines follow `over:` on binaries since [#1938](https://github.com/khawkins98/NewSheep/issues/1938):

```
[TICK-HEALTH] domain=paced clock=cpu late_mean_us=... late_max_us=... late_p50_us<=... late_p90_us<=... late_p99_us<=... late_p999_us<=... late_over_1ms=... late_over_5ms=... late_over_16ms=... late_over_50ms=... early=... wake_ups=...
[TICK-HEALTH] domain=host clock=cpu late_mean_us=... (same fields)
```

With a guest clock armed (`clamp` is the default since [#1938](https://github.com/khawkins98/NewSheep/issues/1938)'s flip; `cpu`/`work` opt in), `tick_func` sleeps to deadlines in the **paced** clock, and the
legacy `lateness_us`/`over:` lines measure the wake-up in that clock. A paced clock that stops
across a host stall therefore reports its own tick as on time, so those lines are circular as a
real-time check. `domain=paced` repeats them as `key=value`. `domain=host` measures the same
wake-ups against a **host** deadline, projected when the deadline is scheduled
(`host_now + (paced_deadline - paced_now)`), so it includes the real time the paced clock did not
credit during the wait. `clock=` names the paced clock (`host` under `NS_GUEST_CLOCK=host` or a determinism switch, else the mode). With
`clock=host` the two lines are one measurement printed twice. **Quote `domain=host` for any
real-time claim.** The legacy lines are unchanged in text, domain and order, and the new tokens
avoid `lateness_us mean=` and `>16ms=`, so existing regexes still match only the legacy lines.
`ns-load-ab` exposes them as `tickhost.<field>` / `tickpaced.<field>` (usable in `bite=`).

**Three renderings, never two.** No `[TICK-HEALTH]` line at all = the binary predates the
instrument. `NON-MEASUREMENT (liveness witness ... is 0)` = the tick thread never woke, and no
statistics are printed at all. Numbers = real, and every one of them carries its denominator.
`Measure` (`SheepShaver/src/include/ns_instrument_guard.h`) exposes no integer accessor, so a
bare late-count *does not compile*.

### Reading `[RATE-HEALTH]`

```
[RATE-HEALTH] starved windows = 0 ...  [witness one-second sampling windows closed = 43]
[RATE-HEALTH] windows=43 span_s=43.573 blocks=74837304 overall_blocks_per_s=1717507
[RATE-HEALTH] per_window blocks_per_s mean=1715944 min=0 max=17096461 (denominator=43 windows)
[RATE-HEALTH] cpu_per_wall mean=1.024 min=0.907 max=1.036 overall=1.024 (denominator=43 windows; RUSAGE_SELF, all threads)
```

* `blocks_per_s` is the **guest-facing** half. Its domain is block dispatches seen by the diag
  region profiler; it is not an instruction count and does not claim to cover every execution
  lane. Use it as a **ratio between two arms of the same binary**, never as an absolute.
* `cpu_per_wall` is the **cause** half: process CPU seconds per wall second, all threads, total
  coverage, no guest semantics. On an oversubscribed host it falls because our threads are not
  being run. `~1.0` means the process is getting about one core's worth.
* A rate claim wants **both** to move. `blocks_per_s` alone can fall because the guest changed
  what it is doing; `cpu_per_wall` alone can fall because the guest went idle.
* The per-window `min=0` is normal on a park boot — guest work is extremely bursty after the VM
  shadow publishes.

⚠ Ledger row `1151-WRONG-DURATION` measured the park `NS_TIME_SCALE`-invariant, which is a real
prior negative against the rate channel mattering to *that* park. `NS_TIME_SCALE` and host
contention are not the same stimulus, so the null constrains this channel without closing it.
Nothing here reopens that row.

### Cost — tick health observer

Accounting is unconditional; only printing is gated. `TickHealth::deliver()` is **measured** at
3.5–4.2 ns per call by `SheepShaver/src/machine/test_ns_tick_health.cpp`, which fails the build
gate above 200 ns — a 2.5e-7 duty cycle at 60 Hz. The rate sampler runs once per second
(`getrusage` + one counter read) on the tick thread, off every hot path.

### `NS_TICK_HEALTH_PERIOD=N` — periodic printing (default: exit only)

Print both receipts every `N` seconds as well as at exit. Off by default because stderr writes
are the part of this instrument that could plausibly perturb anything.

## `[ARENA-WORK]` — guest work counted in the lane the guest is ACTUALLY in ([#1166](https://github.com/khawkins98/NewSheep/issues/1166), 2026-09-04)

`[RATE-HEALTH]`'s `blocks_per_s` is fed by `SheepGuestWorkBlocks()`, which sums
`rgn_jit_blocks + rgn_interp_blocks`. Those are incremented at exactly **two** sites in
`ppc-cpu.cpp`: the legacy cached-JIT dispatcher's heartbeat block, and the cached-interpreter
block dispatcher. **When selector 0 publishes the instruction route at ~5 s the guest leaves
both.** `powerpc_cpu::execute()`'s `do_instruction_jit` loop says so itself — *"VM publication
leaves both legacy heartbeat sites and enters this sealed immediate-use lane"* — and neither that
loop nor `do_interpret` (which serves the relocated 68k DR arena) touches a diag-region counter.

Measured on the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park arm: the legacy lane is in view for **4 of 147** one-second windows
(**2.7 %**), while `cpu_per_wall` holds at ~1.02 and the guest retires **2.38e9** instructions.
`overall_blocks_per_s` therefore reads *(work counted before the freeze) / (whole fixed run
length)* — both terms near-constant — and it read **1.6 % apart** for arms whose real speed
differed by **22 %**.

Ledger disposition: `ledger-history:1166-COMPLETION-TRACKS-MEASURED-THROUGHPUT`.

`[ARENA-WORK]` counts the other side. **No env var: the counter is unconditional**, deliberately,
so a run cannot be a silent non-measurement because a gate was forgotten. It prints at exit (and
with `NS_TICK_HEALTH_PERIOD`, periodically).

```
[ARENA-WORK] windows closed = 147 one-second sampling windows closed  [witness ... = 147]
[ARENA-WORK] span_s=148.769 windows=147  any-lane coverage: 147 of 147 (100.0%)  [denominator = one-second windows closed]
[ARENA-WORK] lane legacy-blocks  = 81327878 PPC block dispatches (diag-region profiler)  [witness ... THIS lane advanced = 4]
[ARENA-WORK]   coverage 4 of 147 windows (2.7%)  in-view 1.016s..4.057s (covered_s=3.041)  rate_over_covered=26745518/s  rate_over_run=546672/s
[ARENA-WORK]   *** rate_over_run IS NOT THIS LANE'S RATE ***: ...
[ARENA-WORK] lane ijit-dispatch  = 99402807 do_instruction_jit sessions (blocks, NOT instructions)  [witness ... = 144]
[ARENA-WORK]   coverage 144 of 147 windows (98.0%)  in-view 4.057s..148.769s (covered_s=144.712)  rate_over_covered=686900/s  rate_over_run=668168/s
[ARENA-WORK] lane arena-insn     = 2379799145 guest instructions interpreted inside the 68k DR arena  [witness ... = 144]
[ARENA-WORK] lane interp-insn    = 2380319608 guest instructions interpreted (all do_interpret)  [witness ... = 144]
[ARENA-WORK] NO SINGLE DOSE: 4 lanes were in view in this run and they DO NOT SHARE A UNIT ...
```

**The handoff is the structural proof**: the legacy lane's last advance and the two new lanes'
first advance are the SAME second (`4.057 s`). One counter stops exactly where the other starts.

### The four lanes, and the units you must not mix

| lane | unit | site |
|---|---|---|
| `legacy-blocks` | PPC **block** dispatches | none new — fed from `SheepGuestWorkBlocks()` by the sampler |
| `ijit-dispatch` | `do_instruction_jit` **sessions** (blocks, NOT instructions) | that loop's head |
| `arena-insn` | guest **instructions** interpreted inside the 68k DR arena | `do_interpret`, riding the arena predicate the dispatcher already evaluates |
| `interp-insn` | guest **instructions** interpreted, all of `do_interpret` | that loop's head; a strict superset of `arena-insn` |

**The receipt never sums them.** A "blocks" number and an "instructions" number differ by the
block length, and adding them is the granularity error `ns_instrument_guard.h` scope-note 2
records.

### What makes it un-misreadable

* **Every lane carries its own denominator.** Each is an `ns_instrument::Measure` whose liveness
  witness is *"one-second windows in which THIS lane advanced"*. This is the exact defect being
  repaired: the old guard's witness was *"windows closed"*, which stays comfortably live while
  the thing it counts is entirely out of view.
* **A blind lane prints `NON-MEASUREMENT`**, and its count is not printed at all. Never a 0.
* **A lane that goes quiet mid-run** has its `rate_over_run` explicitly labelled *not this
  lane's rate*, with the coverage percentage that makes it so.
* **There is no single "the rate".** With more than one lane in view the receipt prints
  `NO SINGLE DOSE` and says a cross-run comparison must **name one lane and use the same one
  in every run**. It used to pick the largest lane for you; the [#1166](https://github.com/khawkins98/NewSheep/issues/1166) gate ladder measured
  that rule selecting `interp-insn` on the fast arms and `ijit-dispatch` on the slow ones —
  silently changing units between the arms of the comparison it existed to serve — so the
  rule was **removed rather than tuned**. With exactly one live lane it prints
  `DOSE lane=<name> ... [the ONLY live lane]`; with none, `DOSE = NON-MEASUREMENT`.
  `lane_rate(lane, ...)` returns a NAMED lane's rate over **that lane's own covered span**.
* **There is no per-lane integer accessor**, so a bare count does not compile. Two NOCOMPILE
  mutants in `test_ns_arena_work.cpp` record this and are checked by a source grep.

### Cost — arena work observer

**Measured, not asserted: 0.154-0.375 ns per tick** (two runs, loaded host) against an empty-loop baseline
(`SheepShaver/src/machine/test_ns_arena_work.cpp`, `-O2`), gated to **fail above 5 ns**. Two new
increments on hot dispatch paths plus one that rides an existing predicate; plain `++` on the
writer (CPU thread only, exactly like `rgn_jit_blocks`), relaxed atomic loads on the 1 Hz reader.
No lock, no allocation, no clock read on the hot path. The 60 Hz `TickHealth::deliver()` budget
is 200 ns because it runs at 60 Hz; this runs ~7 orders of magnitude more often, hence 5 ns.

### `NS_ARENA_WORK_WINDOW_LOG=1` — the per-window series (default-off)

One `[ARENA-WORK-WINDOW]` line per closed second with each lane's rate, so a dose can be
integrated over a window that **ends before the outcome is decided**. The whole-run summary is
partly an outcome on a park arm: a boot that completes goes on to do different work than one
that parks, so using the summary as a dose biases toward confirming the rate channel.

⚠ **The lane-visibility audit cannot see this instrument.** `lane-visibility-audit.py`'s
discovery predicate scans functions **defined in `ppc-cpu.cpp`**; `ns_arena_work::tick` is
defined in a header, so it is neither discovered nor derivable, and a hand-written manifest row
for it is rejected as DECLARATION DRIFT ("derived sites are `<none>`"). The call sites are
therefore wrapped in a file-local `ns_arena_work_site()` in `ppc-cpu.cpp` so the audit can derive
and check them. **A header-defined instrument is invisible to that audit** — worth remembering
before adding another one.

## `NS_M18_DWELL_WORK=1` — `[DWELLWORK]`, the guest's OWN WORK inside the unmask dwell ([#1166](https://github.com/khawkins98/NewSheep/issues/1166), 2026-09-04, DEFAULT-OFF)

**Why it exists.** The QEMU oracle ([`docs/newworld-boot/I1166-QEMU-DWELL-ORACLE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-QEMU-DWELL-ORACLE.md))
measured a HEALTHY 9.2.1 Finder boot of the same park disk: the interval from `ptch` 420's
`move.w d0,sr` at payload `+0x7836` to the worker's exit band is ~13 ms and contains
**16,265–20,863 68k instruction fetches** and **71–94 interrupt services**. Our corpus scored that
same interval in **host seconds only**, so it could not tell *"same work, slower"* (a performance
problem) from *"far more work"* (a fidelity defect). This counts the comparable unit on our side.

```
--env NS_M18_DWELL_WORK=1
```

```
[DWELLWORK] REQUESTED — window = ptch420 payload +0x7836 (unmask) .. exit band +0x78aa/…
[DWELLWORK] ARMED base=0x002c9ff0 open_r24=0x002d1828 (cross-checked, 2 sources) after 70045697 dispatches
[DWELLWORK] @atexit armed=1 base=0x002c9ff0 (from [$1804]-0x6a6e=…, [$0570]-0x4ba8=…, agree=1, …)
[DWELLWORK] @atexit raw_hook_calls=… deduped_68k_dispatches=… windows_opened=1 windows_recorded=1
[DWELLWORK] CONTROL open-landmark +0x7836 = 3 observations … [witness … = 362485567]
[DWELLWORK] CONTROL exit-band (any member) = 6 observations … [witness … = 362485575]
[DWELLWORK] CONTROL exit-band per member run-wide: +78aa:1 +78ac:1 +78b0:1 +78f0:1 +78f6:1 +78f8:1
[DWELLWORK] W0 CLOSED t_open=5.544582 closed_at=+0x78aa dwell_host_s=0.071430
[DWELLWORK] W0 fetches=14137 outside_payload=6909 excursions=100 raw_hook_calls=160718 dedup_factor=11.37
[DWELLWORK] W0 ticks_open=390 ticks_close=470 ticks_delta=80  (EVENT COUNT, NOT A CLOCK)
[DWELLWORK] W0 arena-work deltas: legacy-blocks=0 ijit-dispatch=311071 arena-insn=177542 interp-insn=178591
```

**The unit.** `fetches` is **deduped r24 transitions** = one row per 68k instruction dispatched.
The raw hook-call count is a MULTIPLE of it (measured **11.4x** on a gates-ON boot; the `[FRAMEW]`
lane measured 3x at its own landmark), so **the undeduped number is not the unit** and is printed
separately as the witness. It is the same rule the QEMU plugin counts by, so the two are comparable
1:1; both are **lower bounds** on true 68k retirements, biased the same way. It is **not**
comparable to a PPC instruction count, a block count, or an `ns_arena_work` lane — the lane deltas
are printed beside it precisely so nobody has to guess, and are never summed with it.

**Ticks is an EVENT COUNT, never a clock.** The oracle's 71–94 advances in 13 ms is ~5,200 Hz.
Each `Ticks` read is taken **twice back to back**; a disagreement prints `TICKS-READ-INCONSISTENT`
and disqualifies the endpoint. `Ticks` lives at `$016A`, which is **even but never longword
aligned**, and is spliced from the two aligned words that straddle it.

**`excursions`** (inside-payload → outside-payload transitions) is the **machine-layer-free**
cross-check on the `Ticks` Δ: it assumes no vector number, so the oracle's stub-22 finding — a
**QEMU-model fact** — is never carried onto our machine.

**The exit is a BAND, not an address.** `+0x78aa/78ac/78b0/78f0/78f6/78f8` are five straight-line
instructions with no call between them. Matching `+0x78f8` alone produced the campaign's signature
false headline (*"the rts never executes"*) **twice** on the oracle rig, where that address is
fetched **zero** times run-wide at block granularity. The **per-member run-wide control** is
printed every run: if every member reads 0, a never-closed window is a NON-MEASUREMENT, not a long
dwell.

**The base is RUN-LOCAL and cross-checked.** Derived from BOTH `[$1804] - 0x6a6e` and
`[$0570] - 0x4ba8`; **a disagreeing pair never arms**. `[$1804]` only holds `ptch` 420's vector
from ~t=1.5 s, so the instrument retries every 4096 dispatches and prints the dispatch count at
which it armed — an arm LATER than the unmask would be visible rather than silent.

⚠ **Historical pre-registry failure:** this lane's first smoke boot lost its
static-init exit handler when `[DUMP-DONE]` called `_exit(0)` before older LIFO
handlers ran. The later [dump registry and rescue](#dump-registry--the-exit-dump-census-2026-09-04)
addresses that omission; the original silence is not a current guarantee that
all early handlers are skipped. The lane retains its first-dispatch registration
history. Registration/rescue does not by itself make mutable CPU state race-free.

Unit tested by `SheepShaver/src/machine/test_ns_dwell_work.cpp` (**64 checks**), registered in
`SheepShaver/tools/diagnostics/lane-visibility.json` as `dw_record` (three sites: two legacy-JIT, one interp —
the lane documented to survive the VM-shadow publish). Findings:
[`I1166-IN-DWELL-WORK.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-IN-DWELL-WORK.md).

## `NS_TICK_LATE_INJECT_US` — make the host tick late ON PURPOSE ([#1151](https://github.com/khawkins98/NewSheep/issues/1151), DEFAULT-OFF)

A cheap, deterministic, `n=1` substitute for "boot a second 640 MB guest to starve the first".
A second emulator is expensive, non-deterministic, pollutes the host for every other lane, and
manipulates a **proxy** (CPU contention) for the variable of interest. This knob manipulates the
**mechanism**: it delays the 60 Hz tick thread's wake-up by a configured amount, so *"what does
the guest do when its tick is 50 ms late?"* is directly askable on an idle host with one boot.

```
NS_TICK_LATE_INJECT_US=50000       # add 50 ms of extra sleep before the tick body
NS_TICK_LATE_INJECT_EVERY=10       # ... on every 10th wake-up (default 1 = every one)
NS_TICK_LATE_INJECT_AFTER=30       # ... and only after 30 s of run time (default 0)
```

* **DEFAULT-OFF.** Unset is one predicted-not-taken branch per tick and zero behaviour change.
* **Arming receipt, always, in three states** — `[ARM] NS_TICK_LATE_INJECT_US ARMED` /
  `NOT-REQUESTED` / `UNARMABLE: <reason>`. A non-positive value is *refused with a reason*,
  never silently ignored.
* When armed it prints a loud `[TICK-INJECT] ARMED (DIAGNOSTIC)` banner at thread start and an
  `applied=N total=Nus` line at exit. **A run with this set is never a baseline.**
* The injected microseconds are **not** folded into the deadline schedule, so the lateness is
  real, is what the guest experiences, and shows up in `[TICK-HEALTH]`'s own distribution. The
  health receipt is therefore the injector's positive control: an injector that claims an effect
  the health line does not also show is lying.
* `EVERY=1` at a large `US` also drives the loop past its one-period budget, so it exercises the
  **dropped-tick** path (`resyncs`) as well as pure lateness. Use `EVERY=N` with `N > 1` for a
  cadence-preserving pure-jitter stimulus.

**Which channel it tests:** the **jitter** channel only. It does not starve the CPU thread, so
it does not reproduce the rate channel. For a rate-channel stimulus without a second emulator,
see `docs/archive/2026-11/newworld-boot/I1151-TIMING-HEALTH.md` §5.

## `NS_M18_POST_SWEEP_CALLER=1` — `[POST-SWEEP-CALLER]` ([#1166](https://github.com/khawkins98/NewSheep/issues/1166), DEFAULT-OFF)

## `NS_M18_SELECTOR12_NORMALIZE=1` — `[SEL12-NORM]` ([#1166](https://github.com/khawkins98/NewSheep/issues/1166), DEFAULT-OFF)

Read-only paired observer for A05C `_MemoryDispatch` selector 12. After the
postpublish receipt and two-source payload-base authentication, it retains each
wrapper/worker generation across nested callbacks and records the helper
pre-trim tuple at r24 `base+0x1132`, post-trim descriptor-test snapshot at
`base+0x115e`, direction, loop landmarks, and FE0A selector 8/9 mix. The tagged
generation remains owned through common-exit entry, optional worker-RTS fetch,
wrapper resume/RTS-ready, MemoryDispatch resume/RTS-ready, and the first dynamic
outside-payload fetch. Active owners are separate from the
eight-entry report ring. `NON-MEASUREMENT` means no worker entry was observed;
entered owners left open are printed as `INCOMPLETE`. Read failures, ring drops,
active overflow, and wrong-A7 closure attempts are explicit. It observes both the
Apple interpreter instruction seam and legacy-IJIT block-entry seam; JIT
counts are lower-bound observations, so adjudication rests on ordered states.
Consecutive equal `r24` hook samples are one transition, matching
`NS_DR_R24_STREAM`; an intervening token re-arms the same PC for recursion or a
loop backedge. The authenticated selector-13 return at `base+0x4c58` arms a
one-shot relationship marker: the next genuine selector-12 wrapper is tagged
`POST-SEL13`, and its entry snapshot and eventual final record are pinned by
generation ID outside rolling history. Nested calls may complete first without
stealing that oracle identity. `FIRST-ENTRY-SNAPSHOT` is explicitly only the
first postpublish selector-12 entry and is not the oracle relationship.
That first outside fetch arms a fixed first-4096, non-wrapping semantic tail.
Payload rows carry authenticated executed offsets and separate r24 values;
external addresses are explicitly run-local, never cross-rig identities. A
full tail freezes and reports `tail_overflow`, invalidating absence claims past
the retained boundary.
Arming also hashes the first 64 translated payload bytes with FNV-1a and
requires identity `d5e69250`; a byte-read failure or mismatch fails closed and
is reported explicitly. The semantic receipt attests only
`anchor=ptch420-post-selector13`; ATA-856 provenance remains wrapper/log evidence.
At exit the same recorder emits the portable nine-event `[SEM-LANDMARK-ARM]`
and positive `[SEM-LANDMARK]` ladder used by trajectory comparison. The single
`interrupt-service` event covers authenticated vector-22 `+0x4726` and
vector-26 `+0x473e`; `route=22/26` is diagnostic metadata, not a distinct
cross-rig event. Positive receipts retain their own liveness if the tail later
overflows or remains open, but a nonzero `read_fail` poisons every crownable E
result while leaving raw positive rows intact. This field is `1` for any tuple
read failure, identity read/mismatch, or unauthenticated identity. Rejected
wrong-A7 candidates remain loud in the raw summary, but a later exact-A7 retry
can validly advance the owner. Only `read_fail=0 closed=1 overflow=0` makes an absent landmark a
measured negative. Closure requires the ordered
defer0→acquire→defer1→release→resume783a chain; an isolated `+0x783a` hit does
not close the capture.
The optional worker-RTS fetch remains raw recorder detail because block-entry
execution can legitimately omit that fallthrough fetch.

Read-only ordered snapshots after the authenticated `ptch` 420 selector-13
return. Requires `NS_M18_VM_POSTPUBLISH_RECEIPT=1`, two agreeing dynamic payload
base sources, and exact r24 `base+0x4c58`. It captures the first outside fetch,
the first executable fetch in the same run-local 64-KiB segment as that event's
live A7, and the following `_MemoryDispatch` `base+0x4ba8` re-entry. The segment
classification is geometric only, not an identity claim. Every row includes
D0-D7/A0-A7/SR and bounded code/stack bytes with explicit validity;
`NON-MEASUREMENT`, `NOT-CAPTURED`, and `READ-FAIL` are distinct outcomes.

## `NS_M18_VM_CS_BRACKET=1` — `[VMCS]`, acquire/release generations ([#1166](https://github.com/khawkins98/NewSheep/issues/1166), DEFAULT-OFF)

This read-only probe pins the outermost open ptch-420 VM critical-section
acquire independently while retaining the last 64 nested generations. This is
not optional bookkeeping: the VM worker can remain open across more than 64
normally paired interrupt callbacks, so a rolling ring alone loses the actual
unmatched acquire and falsely blames a newer callback. It pairs releases LIFO and is
hosted at the same two legacy-JIT DR seams and postpublish interpreter seam as
`NS_M18_FRAME_WATCH`, so it sees the lane that remains live after
`[NW-VM-SHADOW] INSTALLED`. Each retained generation includes active DR A7,
logical nesting depth, and the most recently observed ptch VBR stub/vector plus
ROM level-2 entry (`0x5000ec58`), interrupt exit pass (`0x5000ee58`), drain call
(`0x5000ee8e`), and RD/$FE01 (`0x00085ee0`). Addresses are matched as
`r24=leader+2`; the payload base is derived independently from `[$1804]-0x6a6e`
and `[$0570]-0x4ba8` and must agree.

Acquire source is classified from the immediately preceding authenticated call
site: worker `+0x2ebe` or selector callback `+0x4faa`.

The exit receipt prints selector-common/acquire/release liveness, current depth,
release underflow, overwritten-history count, `LAST-MATCHED`, and
`FIRST-UNMATCHED-PINNED-OR-RETAINED`. `overwritten=N` applies only to nested
history; the outer open generation remains pinned. Missing base, dispatch, or
acquire-body liveness invalidates the bracket. `selector-common=0` invalidates
only callback-path claims and prints `CALLBACK-LANE NON-MEASUREMENT`; a directly
classified worker acquire remains valid. Predecessor fields establish chronological
proximity, not interrupt-source causality. The instrument never changes guest
memory, pending state, EOI, SR, vectors, or dispatch.

## `NS_M18_VECTOR_HIST=1` — `[VECHIST]`, WHICH interrupt we service in the dwell ([#1166](https://github.com/khawkins98/NewSheep/issues/1166), 2026-09-04, DEFAULT-OFF)

**Why it exists.** `NS_M18_DWELL_WORK` closed *how much* work the dwell contains and left the
identity of the interrupt open. Two things turned on it: our apparent **167 68k fetches per
service** against the QEMU oracle's **222–229** (cheaper — a different source, or the same source
down a shorter path?), and the **refill term** of the drain-vs-refill margin, which had never been
measured on our machine. This names the vector, on our guest, and measures the arrival background.

```
--env NS_M18_VECTOR_HIST=1        # arm it beside NS_M18_DWELL_WORK, in the SAME run
```

**How a vector is seen — no PIC read, no SR read, no machine-layer address.** `ptch` 420 builds and
installs its **own** 68k VBR forwarding table: 64 six-byte `jmp ([vector])` stubs at payload
`+0x46a2..+0x4822`, table at `+0x45a0`, built by the `subql #6,%a1` loop at `+0x458c` and installed
by the payload's own `movec %a0,%vbr` at `+0x459a`. Vector *i*'s table slot at `+0x45a0+4i` holds
the stub at `+0x46a2+6i`, and each stub's memory-indirect displacement is `4*i` — so **the stub
index is the 68k vector number** and a dispatch carries its vector in its address. That is what
makes the answer comparable with a different emulator's.

**Every run VERIFIES that mapping against the live guest**, per vector, and says so:

```
[VECHIST]   vec 26 slot@0x002ce5f8=0x002ce72e want=0x002ce72e AGREE | forwards through low-mem [0x68] = 0x5000ec58
[VECHIST]   checked=5 agree=4 refused=0 in-window-vectors checked=3 agree=3  <-- every vector that fired IN-WINDOW is live-confirmed
```

A **MISMATCH** is not an instrument fault — it means the guest has re-pointed that vector away from
`ptch` 420's stub since the table was installed, so the label is unwarranted. (Measured: vector 10
is re-pointed in every run.) The low-memory longword printed beside each row is the **handler** the
stub forwards through, which is how the device behind the vector gets named.

**What is counted.** Deduped `r24` transitions landing exactly on a stub **leader**. Mid-stub words
(a stub is three words) are rejected — counting them would treble every service *and* misattribute
it to a neighbouring vector. The **words-per-leader** ratio is printed per vector so that the
oracle's "count words, divide by three" rule can be checked against ours rather than assumed
(measured ≈ 3.0 here).

**Backlog versus arrivals, with all three terms measured.** Services are partitioned
**pre / in-window / post** around the same window `NS_M18_DWELL_WORK` scores, and the report gives
the post-window background rate, the hold-off gap before the unmask (which bounds any backlog), and
a **log2-millisecond time profile** of the in-window services. Bin widths double, so a flat count
column already means a falling rate; a drained backlog piles into the early bins, steady arrivals
give a roughly constant per-bin *rate*. The **pre** rate's denominator is `arm..open`, the interval
a pre-window service could have been seen in — not first-service-to-last-service, which on this
lane's own smoke boot rendered seven services in 342 µs as "17,544/s".

**The `Ticks` cadence block, and why it is load-bearing.** `$016A` is sampled at **arm, open, close
and report**, and both the pre-window and post-window advance rates are printed beside the in-window
one. This exists because the two lanes measurably disagree: `NS_M18_DWELL_WORK` infers services from
the `Ticks` delta, `NS_M18_VECTOR_HIST` observes them at the dispatch address, and on our machine
`Ticks` advances **~4–5 times per exception dispatch inside the dwell** while running at a clean
60 Hz on both sides of it. Without the cadence block that disagreement would have no adjudicator.
**`Ticks` is an EVENT COUNT, never a clock**; the rates printed are advances per *host* second and
are comparable only with each other, within one run.

**Blind when.** This sees only exceptions taken through `ptch` 420's own VBR while that VBR is
installed. An exception under a different VBR, or a service the arena delivers without a 68k
exception at all, is invisible — so an all-zero histogram renders as a **bounded negative** beside
the install control and the liveness witness, never as a vector count of 0. A window that never
closed prints no rate and no backlog split; a window that never opened says the histogram is not
about the dwell at all.

Unit suite: `SheepShaver/src/machine/test_ns_vector_hist.cpp` (84 checks). Findings:
[`docs/newworld-boot/I1166-NAME-THE-INTERRUPT.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1166-NAME-THE-INTERRUPT.md).

## W3 ownership markers
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfMTE3MF9ST01fV1JJVEVfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQURCX0NBUlJZX0VYQ0VTUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQURCX0NBUlJZX1BPTExT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQURCX0ZPUkNFX0hBTkRMRVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQURCX0tFWV9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQURCX0xBVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQURCX1BPTExfSFo -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQURCX1IzX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQVJFTkFfV09SS19XSU5ET1dfTE9H -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQVVUT19DT05GSVJNX1JFUEFJUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQk9PVF9QSEFTRVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQk9PVF9TVEFMTF9TRUNT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQ09QWUJJVFNfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQ1IyX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQ1IyX1RSQUNFX01BWA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQ1VEQV9TUl9MQVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQ1VEQV9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQ1VSU09SX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfREVDX1BST0JF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfREVDX1dSSVRFX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRElBR19JTlNUQUxMX0ZMQUc -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRElBR19SRklfQ09NUEFSRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRElBR19SRklfUFJPQkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRElBR19TRUVEX0RJU1BBVENI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRElBR19WMDIxM19BVEFfT05MWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRE1fRElBR05PU1RJQ19ERVBUSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRE1fRElBR05PU1RJQ19JRA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRE1fRk9SQ0VfQ0ZN -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRE1fU0VBTQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRE1fU0VUX01PREVfU0VMRUNUT1I -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfQTdfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfQTdfVFJBQ0VfU1BPTkxZ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfUjI0X0FMTE9DX1NOQVBTSE9U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfUjI0X09QQ09ERV9TVFJFQU0 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfUjI0X1JJTkc -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfUjI0X1NUQVJUX0JMT0NLX1BD -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfUjI0X1NUQVJUX0hPU1RfU0hVVERPV04 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfUjI0X1NUQVJUX1BD -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfUjI0X1NUUkVBTQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfUjI0X1NUUkVBTV9NQVg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFJfUjI0X1NUUkVBTV9UTUFSSw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFVNUF9MT1dNRU0 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFVNUF9ST00 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFVNUF9ST01fRlVMTA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFVNUF9UUkFQX0JZVEVT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFlOQU1JQ19SRVNJWkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFlOQU1JQ19SRVNJWkVfU0VUVExFX01T -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRFlOQU1JQ19SRVNJWkVfVEVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRTJFX1NIVVRET1dOX1BBVVNFX0FUX01PREFM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRU1VTE9QX0NPVU5UUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRU1VTE9QX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVNDSEVEX1BST01QVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVNDSEVEX1BVTVBTVEFU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVNDSEVEX1lJRUxEX1NMSUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVRIRVJfRExQSV9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVRIRVJfUlhfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVRIRVJfVFhfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVhDX0JBUkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVhDX0VOVFJZ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVhDX0xPR19XSU5ET1c -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVhDX1ND -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVhQRVJJTUVOVEFMX0FUSV9SMTAwX0lERU5USVRZ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVhQRVJJTUVOVEFMX0FUSV9SQUdFMTI4UFNfSURFTlRJVFk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRklMRV9NQVBQSU5HX0dFU1RBTFRfT0JTRVJWRVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRk9SQ0VfQUxUSVZFQw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfR1VFU1RfQ0xPQ0tfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfR1VFU1RfREFUQV9NTVU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfR1VFU1RfSUpJVF9CRUdJTl9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfR1VFU1RfSU5TVFJVQ1RJT05fQTY0 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfR1VFU1RfSU5TVFJVQ1RJT05fQTY0X1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfR1VFU1RfSU5TVFJVQ1RJT05fQTY0X1RSQUNFX1BDUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfR1VFU1RfSU5TVFJVQ1RJT05fTU1V -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSE9TVF9JTlBVVF9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSE9TVF9QVU1QX0ha -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSURMRV9NRU0 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSURMRV9SMzE -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSURMRV9TVEFU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSUpJVF9DQUNIRV9WRVJJRlk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSUpJVF9KT0lOX1NDQUxBUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSUpJVF9TVEFUUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSU5QVVRfTE9DS09VVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSU5QVVRfTU9USU9OX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSU5QVVRfUE9MTF9IWg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSU5URVJQX1BDSElTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSU5URVJQX1BDSElTVF9XQVRDSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSU5URVJQX1JJTkc -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSVJRX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSVRSQUNFX0RVTVBfUEM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSVRSQUNFX0hJ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSVRSQUNFX0xP -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSVRSQUNFX1dBVENIX0VB -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0EwX1dBVENI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0EwX1dBVENIX01FTQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0EwX1dBVENIX1JFRw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0JMT0NLX0ZST05UX0NBQ0hF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0JMT0NLX0ZST05UX1BST0ZJTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0JMT0NLX1BPT0w -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0JUQl9GQVNUUEFUSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0NBQ0hFX0tC -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0NIQUlOX0JSRUFLX1BD -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0NIQUlOX0xPRw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0NIQUlOX09XTkVSX1BST0ZJTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0NIQUlOX1BPT0w -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0NIQUlOX1JFQ1lDTEVfU1RBTEVfT1dORVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0NIQUlOX1NLSVBfU1RBTEVfT1dORVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0NIQUlOX1dBVENI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0NSMFdfTE9H -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0NSX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0RFQlVHX1BD -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0RJQUdfTE9H -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0RVTVBfQVJNNjQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lORElSRUNUX1BST0ZJTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOUFVUX0VER0VfRk9MTE9X -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOUFVUX0VER0VfTEFUQ0hfQ01E -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOUFVUX0VER0VfU1RBUlRfSE9TVF9TSFVURE9XTg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOUFVUX0VER0VfU1RBUlRfUEhBU0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOUFVUX0VER0VfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOVEVSUF9SQU5HRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOVEVSUlVQVF9MT0c -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOVkFMSURBVElPTl9CTE9DS19JTkRFWEVE -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOVkFMSURBVElPTl9GTFVTSF9QUk9GSUxF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOVkFMSURBVElPTl9JTkRFWEVE -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOVkFMSURBVElPTl9QUk9GSUxF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX0lOVkFMSURBVElPTl9TSEFET1dfQVVESVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX01BWF9JTlNOUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX01FTURVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX01FTURVTVBfQVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX01FTURVTVBfUEFUSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX01NSU9fU0lURV9DRU5TVVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX05BVElWRV9NQVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX05PX0NIQUlO -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX05PX0hFQVJUQkVBVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX05PX09F -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX05PX1JPTQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1BIQVNFX0FVVE8 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1BIQVNFX0FVVE9fT1VU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1BIQVNFX0xFREdFUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1BIQVNFX1BD -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1BIQVNFX1NQQU4 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1BST0ZJTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1BST0ZJTEVfRElTQVNN -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1BST0ZJTEVfUEM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1JJTkdfNjhLX01PTklUT1I -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1JJTkdfRFVNUF9BVF9QQw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1JJTkdfRFVNUF9BVF9QQ19ERUxBWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1JJTkdfRFVNUF9PTl9TVEFMTA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1JJTkdfRFVNUF9UUklHR0VS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1JPTV9TSVpF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1NGWF9RVUVVRV9QUk9CRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1NLSVBfT1BD -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1NLSVBfU1BS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1NLSVBfWE8 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1NLSVBfWE8xOQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1NLSVBfWE82Mw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RBUkdFVF9XT1JEUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RBUkdFVF9XT1JEU19GT0xMT1c -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RBUkdFVF9XT1JEU19RVUlFVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RBUkdFVF9XT1JEU19SMV9XT1JEUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RBUkdFVF9XT1JEU19SM19QVFJfT0ZGU0VU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RBUkdFVF9XT1JEU19SM19QVFJfV09SRF9PRkZTRVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RBUkdFVF9XT1JEU19SM19XT1JEUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RBUkdFVF9XT1JEU19SNF9XT1JEUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RBUkdFVF9XT1JEU19SRVBMQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1RSQUNFX1JJTkc -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1ZFUklGWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1ZFUklGWV9CVURHRVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1ZFUklGWV9QQw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1dBVENIX0FERFI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1dBVENIX0RVTVBT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1dBVENIX0ZPTExPVw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1dBVENIX0ZPTExPV19TS0lQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1dBVENIX1JFR1M -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1dBVENIX1NUVUI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTE9HX0ZJUlNUX0JMT0NLUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTE9HX0lMTEVHQUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTE9HX1BQQ0Y -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTExX0ZC -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTExX0ZCX0xPVUQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FDQ0xfQ1RM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FDQ0xfRElTUE9TRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FDQ0xfRElTUE9TRV9DQURFTkNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FDQ0xfSURFTlRJVFk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FDQ0xfTkVFRA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FEQl9FTVVfTE9XTUVN -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FEQl9ITEVfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FERFJFU1NfVFNW -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FMTE9DUkVRX0RVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FMVF9FRFBfVEFCTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FTWU5DX0RFTElWRVJZX0NBUFRVUkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQVBJX0JBU0VfT1ZFUlJJREU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQVBJX0RFVklDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQVBJX0tJTkQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQVBJX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9BQ0NFUFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9BQ0NFU1NfUklORw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9BSU1fUkVMT0NfVjJQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9DQUxMRVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9DQUxMRVJfRlJPTQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9DTURfUklORw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9EQkRNQV9CSU5E -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9RVUVVRV9EVU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9BQ0NFU1NfUklORw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9BR1BfVE9QT0xPR1k -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9BUEVSVFVSRVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9DQVBfVklQX09ORVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9DRU5TVVNfWkVSTw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9NT0RFX0NFTlNVUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9QTTRfMkQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9QTTRfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9QUExMX1JFRl9ESVZfV1JJVEVCQUNL -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9QVUJMSUNfRE1fQ0VOU1VT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9SRVNPTFVUSU9OX0NIQUlO -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9WQkxBTktfSVJR -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9WQkxBTktfU1RBVFVT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9XQVRDSF9NQU5JRkVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUSV9XQVRDSF9SVU5fTk9OQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUUkFQX0hJU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FVRElPX0NBTExCQUNLX1BST0JF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FVRElPX0NFTlNVUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FVRElPX0ZVTExfSExFX0JSSURHRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FVRElPX05BVElWRV9QQVNTVEhST1VHSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FVRElPX1JFRklMTA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FVVE9fT0tfRVhUX0RJQUxPRw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JBVExfT1ZFUlJJREU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JBVF9BUkVOQQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JMVUUzN1NLSVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JMVUVfQUJPUlRfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JMVUVfQ1RY -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JPT1QzX1RBSUxfUkVBQ0g -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JPT1QzX1RSQU5TQUNUSU9O -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JPT1RTVEFDS19QQVRDSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JPT1RTVEFURQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JPT1RfTEFEREVS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JPT1RfTEFEREVSX0NFTExT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JPT1RfTEFEREVSX1RJQ0tT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0JPT1RfU0hJRlQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0M1X0ZFVENI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0M1X0lOTkVSX0pTUl9MQVRDSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0M1X0lOVEVSUF9DT01QT05FTlRT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0M1X1BUQ0g -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0M1X1JFVFVSTl9MQVRDSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTVJFR19EVU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DQU5BUlk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DQU5BUlky -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DQU5BUlkz -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DQU5BUlkzX0JPRFk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DQU5BUlk0 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DQU5BUlk0X0lOSVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DQU5BUlk0X09QVFM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DRU5TVVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DRU5TVVNfSEFTSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DTE9TVVJFX1dBTEs -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9DT05ORUNU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9GT1JHRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9OUkxJQl9CWU5BTUU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9OUkxJQl9CWU5BTUVfRkxBR1M -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9OUkxJQl9QVU1QVEVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9QUk9HUkVTUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9SRVNPTFZFX0xPRw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9ST01MSUJfQ09OTkVDVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9ST01MSUJfQ09OTkVDVF9GTEFHUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9ST09UQ09OTkVDVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9ST09UQ09OTkVDVF9LSU5E -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGTV9ST09UQ09OTkVDVF9SRVE -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NHUlBfSU5KRUNUX1RFU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NIRUNLUE9JTlRfRElS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NMQUlNX0JBU0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NMQVNTSUNfVk1fRElTQUJMRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NPQUxFU0NFX1RSSUc -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NPRkJfUEFSQ0VM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NPTERJTklUX0tEUF9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NVUlNPUl9MT1dNRU1fVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NVUlNPUl9QSU5fRklY -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NVUlNPUl9SRUNUX0ZJWA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RCQVRfSU5KRUNU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RFQ09ERV9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RFQ182MEha -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RFQ19ERUxJVkVSX09GRg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RFVl9BVEE -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RFVl9BVEk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfQk9PVERFVg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfQ0xBU1NJQw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfQ0xBU1NJQ19JTUFHRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfSVNP -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfU0VMRlRFU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfU0VSVkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfVk9MVU1FX1BST0JFX0RJUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU1BBVENIX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU1BMQVlfQlJJREdF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU1BMQVlfUENJ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RSSVZFUl9JTlNUQUxMX0NFTlNVUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RSSVZFUl9JUlFfQ0VOU1VT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RSSVZFUl9NQVRDSF9DRU5TVVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RSX0NSMl9JTkpFQ1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RSX1NUQUNLX1RSQU5TSVRJT05T -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RUX0JMT0I -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RUX01JUlJPUl9GVUxM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RXRUxMX1dPUks -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VBUkxZX0VDQg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VDQl9SRVBVQkxJU0hfT0ZG -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VEUF9BTElBUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VEUF9BTElBU19WRVJJRlk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VEUF9GQVNUTUVN -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VEUF9QQUdFTUFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VEUF9QUk9QQUdBVEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VEUF9SRUxPQw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VNRE5fRFVNUA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VNVUxPUF9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VNVV9MT1dNRU1fUkVBRA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VWTlRfU0lHTkFM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VXQV9GTEFHU19UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VYQ19UUkFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VYSVRfVE9fU0hFTExfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VYVF9FT0lfQVVESVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VYVF9FT0lfUklORw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0VYVF9WRUNUT1JfR0FURQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZFMDZfREVDX0xJRkVDWUNMRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZFMDZfU0VHTUVOVF9ESUdFU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZJUlNUX0lOVEVSUF9TSEFET1dfU0NBTEFSX0xPQUQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZMSU5FX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZSQU1FX1dBVENI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZSQU1FX1dBVENIX0JBTkQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZSQU1FX1dBVENIX0RVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZSQU1FX1dBVENIX1NFTEZURVNU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZSQU1FX1dBVENIX1NQTElU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZSQU1FX1dBVENIX1RPUA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0ZSRUVfVFJJR0dFUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0dTTF9DRU5TVVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0dVRVNUX1ZNX09GRg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0hBTkRMRV9IRFJfV0FUQ0g -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0hFQVZZXzY4Sw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0hFQVZZX1ZFQ19IQUxUX09GRg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0hORk9fUEVORElOR19NSVJST1I -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0hUQUJfRkFVTFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0hUQUJfRkFVTFRfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0hUQUJfUFRFX1NOQVBTSE9UX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0hXSU5GT19BVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0hXSU5GT19QVUJMSVNI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0lETEVfUjMxX1JFU1RPUkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0lKSVRfT1dORVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0lOVEVSUF9XSU5ET1c -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0lQTF9NSVJST1I -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0lSUF9BTElBUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0lSUV9GTElHSFRfRFVNUA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0lSUV9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0pTUl9MRURHRVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0pTUl9MRURHRVJfU0VMRlRFU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0pTUl9MRURHRVJfV0lUTkVTUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0tFWUxBUkdPX0FUQV9QQVJDRUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0xJR0hUXzY4Sw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0xJVkVfRURQX0xBVU5DSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0xPV01FTV9BTElBUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0xPV01FTV9CWVBBU1NfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01FTV9QUlVORQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01FTV9TQ0FO -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01NSU9fUENfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01NVV9MT0c -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01NVV9TMQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01NX1hDVVJfQ09VTlQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01QUF9DT05TVU1FUl9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01QV0FJVDM3 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01TUl9QT1c -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01TUl9QT1dfVFJJR0dFUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05EUlZfU1RBR0Ux -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05EUlZfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0NPUFlfQUNDRVNT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0NPUFlfQUNDRVNTX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0NPUFlfRFNJU1JfRk9SQ0VfQURNSVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0NPUFlfRFNJU1JfRk9SQ0VfQURNSVRfTUFY -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0NPUFlfRFNJU1JfRk9SQ0VfQURNSVRfVElNRU9VVF9T -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0NPUFlfRFNJU1JfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0NPUFlfRU5UUllfQVVESVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0lNQUdFX0JBTks -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0lNQUdFX1RPUA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0lOVEVHUklUWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX05BTUVTUEFDRV9FQVJMWV9BVVRIT1JJVFk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX1NUT1JFX0FVRElU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05PX0JPT1RTVEFDS19QQVRDSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05PX0RJU1BMQVlfVkJM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05PX0VGNF9HVUFSRA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05PX0VNVUxPUF9CUklER0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05PX0VYRUNfUkVUVVJOX0ZJWA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05PX0ZXX0hBTkRPRkY -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05PX0dERVZJQ0VfU0VFRA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05PX0lORk9SRUNT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05PX0tEUF9DQU5BUlk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SS0VZX0RVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05STElCX1BFRl9GSU5BTElaRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05STElCX1BFRl9GSU5BTElaRV9TRUFN -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX0FVVEhPUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX0NSRUFURV9TTU9LRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX0RFTUFORA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX0RVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX0lOSVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX1NNT0tFX0FUX0NIRUNLTE9BRA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX1NNT0tFX1NFTA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX1RSQVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX1VTQl9QQVRI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX1VTQl9QT1BVTEFURQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05SX1VTQl9UT0M -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05VTExUQVJHRVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05XX01FUkdFX09OTFk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfQk9PVFBBVEg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfQ0xBSU1fSU5URUdSSVRZ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfQ0xBSU1fVE9QRE9XTg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfQ09NUEFUX0RSSVZFUlM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfRElTUExBWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfRVNDQ19UT1BPTE9HWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfUEFUSFM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09QRU5QSUNfUkVTRVRfQ1BVMA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BBR0VEX1JFQUQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BBUkNFTF9GSUxF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BDNjhLX1NBTVBMRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BDSV9TQ0FO -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BDX1BST0Y -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BDX1BST0ZfSEFMVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BDX1NBTVBMRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BJQ19WV0lO -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BNTF9GTEFUX1BIWVNfUkVBREVS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BNTF9JREVOVElUWV9QQUdFX0NBQ0hF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BNTF9JREVOVElUWV9QQUdFX1BST0ZJTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BPU1RfTUFLRVJFQURZX0pPSU4 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BPU1RfTVJfRkUwMV9XSU5ET1c -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BPU1RfU1dFRVBfQ0FMTEVS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BPV05BUF9FRV9MT0c -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BST0JFNjhLX01FTQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BST0dSRVNTX0hXTQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BUQ0g0MjBfRFVNUA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BUQ0g0MjBfU0laRV9XQVRDSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BWUl9JTkZP -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1IxMDBfQkxPQ0tNT1ZFX0pPSU4 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1IxMDBfQ09OVkVSU0lPTl9QUk9CRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1IxMDBfQ09QWV9BTElBU19QUk9CRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1IxMDBfTkRSVl9JREVOVElUWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1IxMDBfUElYTUFQX0hBTkRPRkY -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1IxMDBfUURfQ09QWV9DRU5TVVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1IxMDBfUURfQ09QWV9EVU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1Iz -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1I0 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1I3X0ZJWA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9BU1lOQw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9BU1lOQ19DRU5TVVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9BU1lOQ19DSEFJTg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9BU1lOQ19DSEFJTl9DRU5TVVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9BU1lOQ19DT01QQVJF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9CQUNLRU5E -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9DT01QQVJF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9ERUZFUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9ERUZFUl9DT01QQVJF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9SRVNPVVJDRV9DQUNIRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU18zRF9USU1JTkc -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19GSU5ERVJfSE9TVERBVEE -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19GUkFNRV9MSUZFQ1lDTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19GUkFNRV9SRUNFSVBUX0RJUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19GUkFNRV9SRUdJT05fUE9JTlQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19GUkFNRV9SRUdJT05fU0VMRUNU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19GUkFNRV9SVU5fTk9OQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19MQVJHRV9VUExPQUQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19MT1dFUl9VUExPQUQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19QQUNLRVRfUElYTUFQX09XTkVS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19QUk9EVUNFUl9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhQU19TRUxFQ1RFRF9TSU5L -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhfUElYRUxfTEVER0VS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhfUElYRUxfUE9JTlRTX0ZJTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBR0UxMjhfUURfQ09QWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JBTkdFX1dBVENI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JEX0RVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JFQUNI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JFU1RPUkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JPTV9WSVJU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1M5MF9TVEFDSw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NETF9DVVJTT1JfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NFTEVDVE9SMTJfTk9STUFMSVpF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NIQURPV19KSVRfUFJPQkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NISU1fQ0VOU1VT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NOQVA2OEs -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NOQVBTSE9UX0FU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NQQ0ZMQUdfQ1RYX0xPRw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NURVBfQUREUl9CQUQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NURVBfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NZTlRIX1BJQ19USUNL -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NZU1RBU0tfU0hJTQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1NZU1RSQUo -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RJQ0szN01FTQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RJQ0tfRFJJVkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RJQ0tfU1VTVEFJTg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RNX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFQlVGX0xJTkVT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFQlVGX01PREU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFREI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFREJfSklU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFREJfSklUX0NBUA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFREJfSklUX1BDUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFREJfSklUX1BSRUhJU1RPUlk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFREJfSklUX1BSRUhJU1RPUllfQ0FQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFREJfSklUX1BSRUhJU1RPUllfUkVHSU9OUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFREJfUkVHSU9OUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFXzY4Sw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFXzY4S19QQw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFXzY4S19XQVRDSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFX0tDQUxMMTU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFX0tDQUxMU0VR -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFX01QU0VM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFX1NSUjA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VJX0NPUkU5OV9GTEFHUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VJX1VTQl9GRUFUVVJF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VOSVZUQUJMRV9QUk9QQUdBVEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VOUkVBRFlfQ0VOU1VT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VTQl9BVFRBQ0hfVElDS1M -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VTQl9GQUtFX0FQUExFX0lE -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VTQl9MT1dfU1BFRUQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VTQl9NQVNTX1NUT1JBR0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VTQl9NQVNTX1NUT1JBR0VfSU1BR0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VTQl9NQVNTX1NUT1JBR0VfV1JJVEFCTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VTQl9QUk9EVUNFUl9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1YwMjEzX0FUQV9SRVFVRVNUX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1YwMjEzX0VYUEVSSU1FTlRBTA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1YwMjEzX0lOVEVSUlVQVF9BVFRBQ0g -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1YwMjEzX0lOVEVSUlVQVF9DTE9TVVJF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1YwMjEzX0lOVEVSUlVQVF9IRUxQRVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1YwMjEzX0lOVEVSUlVQVF9SRVBMQVk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1YwMjEzX1BQQ19MT1dNRU1fQUxJQVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1YwMjI0X01NVV9BVVRI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZFQ1RPUl9ISVNU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZJQUlOVFZFQ1RfUFVCTElTSA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZJQV9TUl9PUkRFUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZJQV9UMV9GUkVFUlVO -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZJREVPX0FBUExfSU5URVJSVVBUUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX0FDVElWQVRJT05fTEVER0VS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX0NTX0JSQUNLRVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX01PVkVNX0ZSQU1F -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX09SR0FOSUNfR0VTVEFMVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1BBWUxPQURfUkVUVVJOX1JFQ0VJUFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1BPU1RQVUJMSVNIX0FMSU5FX0NPTlRFWFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1BPU1RQVUJMSVNIX0JMVUVfTEVER0VS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1BPU1RQVUJMSVNIX0NPTlRJTlVBVElPTl9UVVBMRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1BPU1RQVUJMSVNIX1BST0RVQ0VSX1JFQ0VJUFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1BPU1RQVUJMSVNIX1IyNA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1BPU1RQVUJMSVNIX1JFQ0VJUFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1BPU1RQVUJMSVNIX1JFQ0VJUFRfQ09NUE9ORU5UUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1BPU1RQVUJMSVNIX1NDSEVEVUxFUl9SRUNFSVBU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1BST1ZJREVSX0xPT1BfUkVDRUlQVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1JFVFVSTl9MRURHRVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZNX1NIQURPV19IQU5ET0ZGX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1dBUk1fRU5UUlk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1dJTERUUkFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1hDVVJfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1hDVVJfVFJBQ0VfQUZURVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1pPTkVXQUxLX0RVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1pPTkVfRFVNUA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTZBX1VTRVJfTVNS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTUFDSElORQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTU1JT19TUEFOX0NFTlNVUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTU1JT19TUEFOX01JWEVEX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTU1JT19TVFJJQ1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTU1JT19USFVOS19TRUxGVEVTVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTkVXV09STERfUkVTVEFSVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTktfREVMSVZFUl9ERUJVRw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTktfUFJPQkVfREVMSVZFUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTktfUFJPQkVfSEFORExFUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTktfUFJPQkVfU0tJUA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTktfUkVHUFJPQkVfUEM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfREVDX1JPVVRFX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfRVhUX0RFRkVSX0xPRw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfRVhUX0RFTElWRVJfTUFY -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfSE9TVElSUV9FREdFX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfSE9TVElSUV9OT19FVkVOVF9HQVRF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfSE9TVElSUV9TVEFSVF9HQVRF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfSVJRX0NPTlNVTUU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfSVJRX0RJVg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfTU9ERUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfTk9fU0ND -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfTk9fVElDS19CVU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfUElD -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfUElDX0ZPUkNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfUkVUQUlOX1NDU0lfVkFSMg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfU1lOVEhfRU5UUlk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfVElDS19IQU5ET0ZG -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfVE1fVEFTS19GT1JDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfVklBX0lGUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfT0ZDSV9EVF9EVU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfT0ZDSV9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUElDX0ZPUkNFX0VPSV9DTEVBUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUElDX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUE1MX1ZFUklGWV9JREVOVElUWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUFJPQkVfNjhL -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUFJPQkVfNjhLX0FMTEJBTkRT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUFJPQkVfQ0FQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUFJPQkVfR0FURV9DQVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUFJPQkVfR0FURV9TS0lQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUFJPQkVfTElORUFS -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUFJPQkVfUEM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUjEwMF9BUlRJRkFDVF9QSVBFTElORV9IQVNI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUjEwMF9GRU5DRV9USU1FTElORQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUjEwMF9ISURERU5fSEFTSF9QUk9CRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUjEwMF9LRVlFRF83REU0X0NBUFRVUkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUjEwMF9MQVNURkFJTDEyX0NBUFRVUkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUjEwMF9WSVNJQkxFX1dSSVRFUl9QUk9CRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUkFHRTEyOF9SRVBBSU5UX0xFREdFUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUkFHRTEyOF9WSVNJQkxFX1dSSVRFUl9QUk9CRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUkFURV9XSU5ET1dfTE9H -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUkVQQUlSX0RFQlVH -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUkVQQUlSX1BIQVNFX0xFREdFUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUklOR19EVU1QX0ZST00 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUklOR19XSU5ET1c -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUk9NX0NPTVBBVF9QQVJJVFk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUk9NX05PXzkwNA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUk9NX1BBVENIX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUk9NX1NLSVBfSlVNUDY4Sw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUlBDX0RJU0NPVkVSWV9GSUxF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUzFfQkVOQ0hfVk1BQ0NFU1M -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfU0FDUklGSUNFX1ZNX0RFQ0lTSU9O -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfU0NDX1JYX0lOSkVDVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfU0VFRF9NRU0 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfU0lMSUNPTlNIRUVQX0NPTlNPTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfU1RPUkFHRV9JT19QUk9GSUxF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfU1RVQl9UUkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfU1lOVEhfREVD -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVSTV9EVU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9EQVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9EQVRBX01NVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9EQVRBX01NVV9PVVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9ERUNfUEVORElORw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9EU0lTUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9EVU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9FWENfU1RBVFM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9FWENfU1RVQg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9FWFRfUEVORElORw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9IRVg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9IRVhfRklMRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9IT1NUX0lSUQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9JTklU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9JTlNUUlVDVElPTl9NTVU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9JTlNUUlVDVElPTl9NTVVfT1VU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9KSVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9KSVRfQ0hBSU5fSU5WQUxJREFUSU9O -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9KSVRfSU5ERVhfUEFSSVRZ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9NU1I -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9SRVFVSVJFX0ZQVV9FWENFUFRJT05T -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9WREVfUkVDT05ORUNU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVElDS19IRUFMVEhfUEVSSU9E -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVElDS19MQVRFX0lOSkVDVF9BRlRFUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVElDS19MQVRFX0lOSkVDVF9FVkVSWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVElDS19MQVRFX0lOSkVDVF9VUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVElNRV9TQ0FMRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVUlfRFVNUF9ESVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVVNFX0pJVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVklBX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVklERU9fTU9ERV9MSVNU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVklERU9fUkVGUkVTSF9TVEFU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVk1fUEFHRV9DRU5TVVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVk1fUEFHRV9DRU5TVVNfVE9VQ0g -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVk5DX0lOUFVUX1RSQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfV0lORE9XX1RJVExF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfWFBSQU1fVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQVJFTkFfV09SSw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfQ1VEQV9TUl9USU1FUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVhQRVJJTUVOVEFMX0FUSV9SMTAwX05EUlY -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfRVhQRVJJTUVOVEFMX0FUSV9SQUdFMTI4UFNfTkRSVg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfR0RNX1NQQU5fT05DRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSUpJVF9DQUNIRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX01NSU9fU0lURV9CSU5BUllfU0VBUkNI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX01NSU9fU0lURV9ESVJFQ1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1NLSVBfVkFP -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1NLSVBfVlhP -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfSklUX1NLSVBfWE8zMQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FEQl9ITEVfQlJJREdF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FTU0VU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQVBJX0lNQUdF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9JTUFHRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9TTEFWRV9JTUFHRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0FUQV9TTEFWRV9SRU1PVkFCTEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NGR0lORk9fTUlSUk9S -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RFVl9BVEFQSQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RFVl9VU0I -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfQ0xBU1NJQ19ERUxBWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfQ0xBU1NJQ19FWFRGU19QUk9CRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfQ0xBU1NJQ19STw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU0tfVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RJU1BMQVlfREVWSUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0RUQkFTRV9QUk9QQUdBVEU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0xJVkVfS0RQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0xPV01FTV9DT0hFUkVOVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X01NQ0JfTUFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0tEUF9MSVZF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX01FTV9DQVJWRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX1NVUEVSVklTT1I -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05XX0RJU0tfQVVUT01PVU5U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05XX05PX0NMQVNTSUNfVklBSU5U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfQUFQTF9JTlRFUlJVUFRT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfQURC -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfQ0hPU0VOX0lIQU5ETEVT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfQ09NUEFU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfQ1BVX1BST1BT -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfSUNfQ0VMTFMy -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfSUNfUEhBTkRMRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfSU5URVJSVVBUUw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfTUFDSElORV9JRA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfTUFDSU9fQUREUg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X09GQ0lfTUFDSU9fQ0VMTFM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BBR0VEX01NVQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1BPV0VSTUdSX1BBUkNFTA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQU1QT0xJTkU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1VTQl9ISURfTU9VU0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTU1JT19CVVM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTU1JT19TUEFOX0ZBU1Q -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTU1JT19TUEFOX0hVTEw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfREVDX1BVQkxJU0hFRA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfRFJfUjBfSU5WQVJJQU5U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfRUVfUklTRVI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfRkUxRl9TVVJGQUNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfSE9TVF9JUlE -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfTU1fUE9PTA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfTU1fU1dJVENI -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfU0NfU1VSRkFDRQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfVE1fVFJBUFM -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTldfVFJBTVBPTElORQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfUk9NX0xFTklFTlQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVElDS19IRUFMVEg -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVElDS19IRUFMVEhfUkFURQ -->


---

<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0NMT1NJTkdfUkZJX1JFQ0VJUFQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0lOVEVSUF9GMjBfQ09OVEVYVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0lOVEVSUF9GMjBfVEFCTEVfQ09OVEVYVA -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X0lOVEVSUF9GMjBfV1JJVEVfUVVFUlk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X05LX0NPUFlfRU5UUllfVFlQRUQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JGSV9CWVBBU1NfR0FURVdBWQ -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JGSV9QVUJMSUNBVElPTl9SRUNFSVBU -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1JGSV9TQ0hFRFVMRVJfRk9SSw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1RSQUNFREJfUk9VVElORw -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZFQ1RPUl9DTE9TRV9BTlk -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZFQ1RPUl9FWENVUlNJT05fVFJBQ0U -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfTTE4X1ZFQ1RPUl9MQU5F -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9EQVRBX01NVV9DQVNF -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9EQVRBX01NVV9ST00 -->
<!-- W3:OWNER fact=DIAGNOSTICS key=instrument:TlNfVEVTVF9ST1VUSU5HX0JPVU5E -->
## Frontier instruments merged from `diag/1151-frontier-20260907` ([#1227](https://github.com/khawkins98/NewSheep/issues/1227)/[#1248](https://github.com/khawkins98/NewSheep/issues/1248)/[#1249](https://github.com/khawkins98/NewSheep/issues/1249)/[#1277](https://github.com/khawkins98/NewSheep/issues/1277))

> These sections were written against the pre-W2.2 DIAGNOSTICS.md and are preserved verbatim here.
> Their headings are load-bearing: `DIAGNOSTIC-INDEX.md` rows and other documents link to these
> anchors by name, and `<repo-root>/tools/check_generated_views.py` fails on a stale one.

## Default-off interpreter F20 PRE-ACCESS context

`NS_M18_INTERP_F20_CONTEXT=1` with exact `NS_USE_JIT=0` emits at most
one context row from the scalar non-update, non-reversed STW specialization:
fixed PC68061414, EA00000f20, width4 and primary opcode36. Gate values
other than those exact strings do not enable it. The check follows computed EA,
before canonical routing selection or the access; it does not select a route.

```text
[INTERP-F20-CONTEXT] boundary=PRE_ACCESS pc=<8hex> op=<8hex> ea=<8hex> rs=<decimal> source=<8hex> msr=<8hex> sdr1=<8hex>
```

Fields retain the actual decoder word and executing CPU registers, copied before
stdio. Only full op90900000/RS4 at the fixed PC/EA qualifies the named fill
attempt. Another primary36 word can consume the one-shot: retain it literally
as INCONCLUSIVE, not a substitute or retry condition. Missing/truncated output
is UNKNOWN; a directly captured zero CPU field is a real value.

The context row proves attempted-instruction context only, not completion,
destination, PML, mapping, JIT/native or fault-helper behavior. With the optional
query below off, the original single-row behavior is preserved: no SR/BAT copy,
guest-memory read or MMU query. Stderr writes/flushes can perturb host timing.

### Optional uncached WRITE side evaluation

Exact `NS_M18_INTERP_F20_WRITE_QUERY=1` additionally requires both original
gates and literal op90900000/RS4. Absent, zero or malformed query-gate values
leave context-only behavior; the query gate alone cannot enable the observer.
The original one-shot covers the entire group and is consumed before output
or evaluation. An unexpected primary36 word consumes it without a query.
There is no alternate selector, retry or second sample after partial output.

The observer copies CPU SR0 and architectural DBAT0U/L through DBAT3U/L
(`sr[0]`, `bat[8..15]`) before stdio, then calls the existing
`guest_data_mmu_live_evaluate_span(0x00000f20u, 4, VM_DATA_WRITE)` once.
The direct architecture row retains literal CPU zeros independently of the
evaluator's success. It is not the historical live-KDP software BAT table.

After the context row, the optional group has these fixed formats. The WALK row
requires `range_valid=1`; exactly one route-specific CANDIDATE row requires
`candidate_valid=1`.

```text
[INTERP-F20-ARCH] sr0=<8hex> dbat0u=<8hex> dbat0l=<8hex> dbat1u=<8hex> dbat1l=<8hex> dbat2u=<8hex> dbat2l=<8hex> dbat3u=<8hex> dbat3l=<8hex>
[INTERP-F20-WRITE] status=<name> status_id=<u> range_count=<u> first_failure=<u> returned_attempted_reads=<u> range_valid=<0|1>
[INTERP-F20-WALK] status_id=<u> ea=<8hex> width=4 candidate_valid=<0|1> write_permitted=<0|1>
[INTERP-F20-CANDIDATE] kind=REAL pa=<8hex>
[INTERP-F20-CANDIDATE] kind=BAT pa=<8hex> pair=<u> upper=<8hex> lower=<8hex> pp=<u>
[INTERP-F20-CANDIDATE] kind=PTE pa=<8hex> slot=<u> secondary=<u> pte0_address=<8hex> pte1_address=<8hex> pte0=<8hex> pte1=<8hex> sr=<8hex> key=<u> pp=<u>
[INTERP-F20-WRITE-END] evaluation_returned=1
```

Including context, at most six observer lines are emitted, each under384 bytes
and the fixed group under1024 bytes. These format bounds and the evaluator's
read-count bounds are not hard wall-time bounds or a cap on unrelated logging.
WRITE-END means the evaluation returned, not that WRITE was permitted or that
the following store completed. Missing/malformed/truncated groups are incomplete;
retain independently complete context/architecture rows without inferring a
missing candidate's PA or status.

Evaluation status IDs are 0 PermittedIdentity, 1 PermittedTranslation,
2 ArchitecturalFault, 3 InvalidInput, 4 ReaderFailure and 5 ReaderBudgetFailure.
Unknown IDs print Unknown without range/candidate details. Range validity
requires a known non-InvalidInput status, exactly one F20/4 range with walk EA
F20, and first_failure255 for permitted statuses or0 otherwise.

Walk status IDs are 0 INVALID_ARGUMENT, 1 RESOLVED_REAL, 2 RESOLVED_BAT,
3 RESOLVED_PTE, 4 DIRECT_STORE, 5 TRANSLATION_MISS, 6 PROTECTION and
7 BACKEND_FAILURE. Candidate emission checks status/address consistency,
selected-entry discriminators and address-offset invariants. These are limited
consistency guards, not independent full MMU revalidation. Seeded emitter
controls do not certify that a candidate is architecturally realizable.
PermittedIdentity means PA==EA, including possible BAT/PTE results; it does not
mean DR0 or REAL. A REAL candidate requires the identity result and absent
BAT/PTE entry sentinels. A qualified PROTECTION candidate is shown with
candidate_valid1/write_permitted0, even if PA==EA. A miss, direct-store segment,
reader failure or partial PTE does not supply a candidate; nonzero fields alone
never qualify one. SR/key are reported only for a qualified PTE candidate.

InvalidInput collapses missing/poisoned geometry, unavailable CPU/PML state,
register-parity failure and final owner/scope/generation/state revalidation
failure. Its returned_attempted_reads0 can replace a provisional evaluation
that already read physical words; it proves neither zero physical reads nor
a particular PML fault. The reported count is always the returned count.
ReaderFailure is a failed translation-word read, not a translation miss.
An uncached miss says nothing about cached routes or earlier table contents.

The evaluator uses existing CPU/PML pre/post checks and registered-RAM-only
BE32 translation-word reads, rejecting MMIO/apertures. This one-page query
requires at most17 reader calls under the unchanged64-call defensive ceiling;
it does not dump whole PTEGs or read the store payload. It performs no payload
transaction, PTE R/C update, fault delivery, mapping write or change to the
following store path. Pair checks do not make mutable PTE bytes an atomic
snapshot. A candidate is an uncached architectural WRITE side-evaluation result,
not the consumed emulator route, a host-backing certificate or the intended
semantic68k representation. No store completion, QEMU phase equivalence,
mapping repair, VM/Finder progress or causal conclusion follows.

## Default-off interpreter F20 TABLE PRE-ACCESS context

Exact `NS_M18_INTERP_F20_TABLE_CONTEXT=1` plus exact `NS_USE_JIT=0`
enables at most one independent table row. Every other string disables it.
The selector requires actual PC68061474, full opcode90910000 (stw r4,0(r17)),
computed EA00000f20, width4, non-load, non-update and non-reversed form.
Unexpected register values are not filtered. Gates are cached on the first
matching invocation; changing the environment mid-process is unsupported.

The STW specialization's table one-shot is independent of fill/context/query:
nonmatching attempts do not consume it, table mode requires none of their gates,
and query alone cannot enable table mode. All nine uint32 fields below are
copied from the executing CPU/decoder/computed EA before stdio; the table
one-shot is consumed before output, after EA calculation and before canonical
admission or access.

```text
[INTERP-F20-TABLE] boundary=PRE_ACCESS pc=<8hex> op=<8hex> ea=<8hex> r4=<8hex> r17=<8hex> r24=<8hex> r27=<8hex> r18=<8hex> r19=<8hex>
```

Each field is exactly eight lowercase hex digits, including raw zero/ffffffff
and the whole R27 word without sign-extension normalization. One newline-terminated
row is written and flushed to stderr. There are no diagnostic guest-memory reads,
MMU queries, routing/admission calls or guest architectural writes. Stdio can
perturb timing; GPR accessors can update diagnostic register-use counters in
profiling builds, so this is not a claim of zero host-side effects.

The glue convention maps R17/R18/R19 to A1/A2/A3; raw PPC labels do not assert
that this invocation followed the static initializer. A complete unique row
qualifies the selected interpreter attempt's opcode and live operand/fetch context,
removing the old native RSTATE sampling ambiguity. A matching context is only
consistent with the static caller, not full executed MOVE/dispatch-copy identity;
R27 is not automatically the original MOVE opcode. No prior source-table load,
intended consumer, backing requirement, vector ownership, actual store endpoint/
completion, mapping repair or VM/Finder result follows. Missing, partial or
duplicate output is INCONCLUSIVE, not execution absence or permission for a
fallback selector, memory read or automatic retry. A complete disagreeing row can
reject the particular context hypothesis, not establish a replacement cause.

## Default-off same-store routing observation

`NS_M18_TRACEDB_ROUTING=1` requires an armed native TraceDB output,
exact ordered `NS_M18_TRACEDB_REGIONS=f20:10,68fecf20:10` and hexadecimal
`NS_M18_TRACEDB_JIT_CAP=1000` (4096 records). Only fully contained four-byte
natural stores qualify. This describes coverage, not authorization for a boot.

The sidecar separates proof-pruned **current classifier policy**, comparative
read-only **PPC WRITE translation**, and checked registered-physical-F20..F2F
words before/after. Current policy uses the interpreter request's inactive-IRP
construction, not authenticated guest IRP absence. High-window cached HTAB
levels outside0/1 remain incomplete; no fabricated complete request or intended
68k namespace authority follows from a current EMU result.

`ROUTINGv1` readiness/attempt flags, per-range PA validity and indexed word fields
must accompany generation/sequence/bracket-site joins. Unavailable walks omit PA;
PA0 is meaningful only when valid. Reserved ST opcode/host metadata requires
the matching sidecar and a published primary row; older ST captures lack it.
An interrupted pending record exposes immutable identity, not unfinished payload.
Sidecar completion can precede primary-head publication. Cap/output failures and
missing after samples are coverage limits, not proof of a fault. A word/lane
bracket is not whole-STVX completion, atomicity or direct-RAM execution.

The cached HTAB peek does not initialize its gate; existing configured
`NS_GDM_SPAN_ONCE`, `NS_MMIO_SPAN_HULL`, `NS_MMIO_SPAN_FAST` helpers may initialize
and affect diagnostic stderr/counters/timing. No guest/PTE R/C mutation is intended;
this is not a zero-host-state or zero-timing-cost claim. Fatal drain requires the
same or stopped producer. Synchronous CPU refusal and the macOS registered CPU
fault waiting for its Mach-worker reply satisfy the source-derived precondition;
arbitrary other-thread/concurrent draining is not qualified.

The separate `NS_TEST_ROUTING_BOUND` is a compile-only host fixture, not this
guest instrument; use its [owning driver recipe](../jit-test/README.md#compile-only-cache-bound-fixture).
See [host receipts and retained failures](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-VECTOR-OBSERVER-AUTHENTIC-20260908.md#same-store-observer-and-byte-budget--private-host-qualification)
and the [compiler byte-budget contract](AARCH64_JIT_RUNTIME_CONTRACT.md#code-cache-byte-budget).

### Default-off QEMU TABLE operation qualifier

The base `tools/qemu-memwatch-plugin.c` accepts strict `qualify=1` (absent/`0`
preserves legacy behavior). It qualifies the QEMU operation independently, so a
shared PC or pointer-like value cannot silently establish a Sheep comparison.
The required resolved configuration is PPC32 system emulation with initial/max
one CPU, exact callback PC `68061474`, start VA `f20`, write4, PA capture,
`max=1` and `stopn=0`. This is resolved-configuration validation, not a strict
grammar for all legacy argument spellings. Exact plugin arguments:

```text
qualify=1,access=w,pc=0x68061474,addr=0xf20:0xf20,size=4,pa=1,max=1,stopn=0,regs=r4,regs=r17,regs=r24,regs=r27,regs=r18,regs=r19,regs=msr,regs=sdr1,mem=@0x68061460:64,mem=r24:-64:96,mem=r18:-4:16,mem=r19:0:40
```

Each record reports callback store value/PA plus validity-qualified translation
instruction bytes, eight registers, and four candidate memory windows totaling
216 requested bytes.
No expected value, PA or exact opcode filters the event. Normal-STW class in
callback memory order plus actual MSR.LE agreement qualifies numeric register
decoding (SDR1 included); other/unknown cases retain available raw bytes.
Register `*_ok`, `*_n` and `*_valid` distinguish genuine four-byte zero from
failure, short/unsupported width and unknown byte order. Invalid numeric bases
suppress relative memory reads; signed bounds reject address underflow/overflow.
Window `mN_req/ok/got/valid` independently qualify API success and exact length;
only complete reads emit bytes. Debug memory windows are loaded bytes, not proof
of prior execution or pending-store readback; the stored value comes from the
memory callback API.

`tb_size4`, `tb_got`, `tb_valid`, `tb_bytes` describe the per-translation copy.
`qual_end=1` means formatting completion, not full validity or semantic PASS.
`max=1` caps logging/expensive reads, **not process lifetime**; owned finite
cleanup remains required. Do not reuse a value-filtering or zero-collapsing
parser. This contract establishes neither Sheep backing nor VM/Finder progress.

Normal host controls (repository root; no guest):

```sh
python3 SheepShaver/tools/tests/test_qemu_memwatch_pa.py -v
python3 SheepShaver/tools/tests/test_ss_tracedb_capture_qemu.py -v
```

The PA runner compiles the actual C fixture with `-Wall -Wextra -Werror` and runs
default, `--widths` and `--qualifier` modes. Implemented-artifact qualification:
all three C modes PASS, PA runner 4 tests PASS, capture regression 5 PASS. These
synthetic API/format controls do not prove real callback register synchronization
or guest loaded-operation identity.

### NK-COPY-TYPED index reference row

| Control | Reference |
|---|---|
| `NS_M18_NK_COPY_ENTRY_TYPED=1` | Default-off bounded typed **entry disposition** observer; requires admitted `NS_M18_NK_COPY_ENTRY_AUDIT=1`, `NS_JIT_NO_CHAIN=1` and the runtime disabled-chaining receipt. Selects one authenticated primary `500f4e40` overlap before output suppression/caps; classifies source-read and destination-write intents in two observational page-walk passes. `[NK-COPY-TYPED]` phases are armed/refusal/selection/capture/walk/closure. See [typed entry contract](#nk-copy-typed-entry-disposition) for caps, custody and INCONCLUSIVE rules. No live qualification or copy/Finder result is asserted by this reference. |

### CFM `GetSharedLibrary` store-head diagnostic format repair (2026-09-08)

**Diagnostic format repair (2026-09-08; host/build evidence only).** The post-return
`fprintf` previously omitted an address conversion in each of the three store-head groups:
`%08x->%08x %s` received address, before, after, string. This is a real variadic type mismatch
(`%s` could consume an integer), not merely a compiler false positive. Each group now uses
`[0x%08x] %08x->%08x %s`; all 26 argument expressions and their order, gates, guest call and
outcome text are unchanged. The affected diagnostic is reached only after the gated
`GetSharedLibrary` call returns; this repair does not explain the historical spin below.

One host-only, all-changed sentinel check extracted the **entire exact edited call** from source,
checked all 26 conversions/argument expressions, compiled with `-Werror=format` and
`-Werror=format-extra-args`, and verified distinct numeric fields and all five
address/before/after/string groups. It passed; unchanged-string branches were not exercised.
A fresh, uncached build also completed successfully, with no glue format warning; unrelated
format warnings remained. Evidence identity: glue source SHA256
`3064d4a1776a74a9f1ba55fe4b779f78081954edc4058bbc2c1b3982dc5b5e5d`, extracted call
`2f8d2b204d32ea2e6eef7ec75cae565ed2fc99caae6338c613902d0b6b05ec54`, emulator binary
`7cbd461aab58fab54c09071a9a349234669afa595ba5d159426057b08822bc97`.
No guest ran and the CFM gate was not activated. No crash reproduction/prevention measurement,
VM cause, registration success or boot progress is established; no guest state was forged.
These isolated host/build results do not substitute for integrated branch-tip publication gates.

## NK-COPY-TYPED entry disposition

`NS_M18_NK_COPY_ENTRY_TYPED=1` is default off. Its literal `=1` is parsed only
after the existing `NS_M18_NK_COPY_ENTRY_AUDIT=1` and `NS_JIT_NO_CHAIN=1`
admission; require the actual JIT disabled-chaining receipt as well as the
`[NK-COPY-TYPED] armed` line. The observer inherits exact-v02.27 ROM opcode
and materialized-PC authentication. Neither this reference nor the
[approved plan](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-TYPED-ENTRY-PLAN-20260907.md)
asserts completed code review, post-change gates or a qualified live capture.
No new boot recipe is supplied here.

The first valid primary `500f4e40` invocation whose destination overlaps
`[00f1ad34,00f1ad38)` consumes one selection before capture, output suppression,
caps or walks. Sibling `500f4f44` does not select. Empty/wrapping extents receive
at most one separate refusal without consuming selection; a selected over-cap
invocation terminates INCONCLUSIVE rather than selecting a later copy.

The helper classifies every intersected page with source **READ** and destination
**WRITE** intent, preserving exact operand subranges. Hard caps are eight pages
per operand, 32 walks across two passes, 1024 attempted physical-word reads and
65536 bytes of total typed-observer receipts (including armed/refusal), with 2048 bytes reserved for
closure. It compares CPU/PML snapshots before and after each pass, including
owner cookie, scope serial and geometry, plus both ordered walk results and
consumed reader transcripts. Registration coordinates are process-local;
request operands are adapter-captured, not independent guest-owner validation.

`[NK-COPY-TYPED]` reports `armed`, bounded `refusal`, then selected-observation
`selection`, `capture`, `walk` and immediate `closure` phases. Armed/refusal
and selected phases carry `native_copy=NOT-YET-ENTERED`; selected phases also
carry nonce/serial. Reader tuples identify physical
address and success; failed values render `--------`, never measured zero.
Route fields are status-dependent. Require complete closure and coverage;
missing/partial output, unavailable or changed state, backend failure, caps or
no selected entry are INCONCLUSIVE. No selection also needs existing positive
entry liveness to distinguish an uncovered run. An atexit summary cannot repair
missing closure.

A complete translation miss, protection or direct-store result is a legitimate
**entry classification**, not guest fault delivery or copy completion. Equal
snapshots are non-atomic sampled consistency, not proof about later native
accesses or an unseen intervening change. Raw guest page-table evidence does
not identify the PMDT/FPL producer, intended reservation or operand lifetime.
The observer performs no payload reads, MMIO callbacks, PTE R/C updates,
transaction execution, fault injection, guest writes, mapping/authority changes
or engine changes. Entry disposition supplies no Finder or VM-on acceptance.

## Combined native-vector fixture observation limits

Retired in [#2210](https://github.com/khawkins98/NewSheep/issues/2210) step 2: `run-native-vector.py --ab-only` and `run-native-cache.py`
armed the research physical-F20 route and were removed. The
[retirement audit](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/VECTOR-LANE-COMPATIBILITY.md#fixture-dispositions-2210-step-2)
states the lost coverage; the
[combined qualification record](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-COMBINED-VECTOR-PLAN-20260908.md)
keeps the historical results.

## Bounded vector excursion observer

> **RETIRED 2026-11-27 ([#3380](https://github.com/khawkins98/NewSheep/issues/3380) item 1):** `NS_M18_VECTOR_EXCURSION_TRACE`, its observer header
> (`ns_vector_excursion_observer.h`), its unit (`test_vector_excursion_observer.cpp`), and the
> always-false `ns_vector_route` member were deleted after `src/machine/wp3-stage3/check_wiring.py`
> received its compile-time-inert SRR-write ordering seam (`ns_wp3_srr_write_before`/`after` in
> `ns_wp3.h`). The closing-RFI subsections below were retired earlier with [#2210](https://github.com/khawkins98/NewSheep/issues/2210) step 3 / [#3378](https://github.com/khawkins98/NewSheep/issues/3378).

### Closing-RFI register receipt

> **RETIRED 2026-11-27 ([#2210](https://github.com/khawkins98/NewSheep/issues/2210) step 3 / [#3378](https://github.com/khawkins98/NewSheep/issues/3378)):** `NS_M18_CLOSING_RFI_RECEIPT`, `[CLOSING-RFI]`,
> and `test_closing_rfi_receipt` were deleted with the research vector lane; kept as a heading stub
> for archived CHANGELOG/USER-HANDBOOK links.

### Optional candidate SRR publication receipts

> **RETIRED 2026-11-27 ([#2210](https://github.com/khawkins98/NewSheep/issues/2210) step 3 / [#3378](https://github.com/khawkins98/NewSheep/issues/3378)):** `NS_M18_RFI_PUBLICATION_RECEIPT`,
> `[RFI-PUBLICATION]`, and `test_rfi_publication_receipt` were deleted with the research vector
> lane; kept as a heading stub for archived CHANGELOG/USER-HANDBOOK links.

### Optional closing-RFI bypass gateway

> **RETIRED 2026-11-27 ([#2210](https://github.com/khawkins98/NewSheep/issues/2210) step 3 / [#3378](https://github.com/khawkins98/NewSheep/issues/3378)):** `NS_M18_RFI_BYPASS_GATEWAY`, `[RFI-BYPASS]`,
> and `test_rfi_bypass_gateway` were deleted with the research vector lane; kept as a heading stub
> for archived CHANGELOG/USER-HANDBOOK links.

### Optional closing-RFI scheduler fork

> **RETIRED 2026-11-27 ([#2210](https://github.com/khawkins98/NewSheep/issues/2210) step 3 / [#3378](https://github.com/khawkins98/NewSheep/issues/3378)):** `NS_M18_RFI_SCHEDULER_FORK`, `[RFI-SCHED-FORK]`,
> and `test_rfi_scheduler_fork` were deleted with the research vector lane; kept as a heading stub
> for archived CHANGELOG/USER-HANDBOOK links.

### Excursion prefix trace

> **RETIRED 2026-11-27 ([#3380](https://github.com/khawkins98/NewSheep/issues/3380) item 1):** `NS_M18_VECTOR_EXCURSION_TRACE` and `[VEC-EXCURSION]`
> were deleted alongside the research vector observer. Retained empirical captures live in
> [Host/synthetic and plain-JIT receipts](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-VECTOR-OBSERVER-VALIDATION-20260908.md)
> and [authentic prefix and realm limits](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-VECTOR-OBSERVER-AUTHENTIC-20260908.md).

### Historical catalogue corrections and current owner

The W2.2 migration pinned historical `purpose` text. Its separate
`check_diagnostic_doc_parity.py` checker is now archived under
`docs/archive/2026-09-freeze/tools/`; that historical constraint does not forbid a reviewed
correction to the owning [`instruments.yaml`](diagnostics/instruments.yaml) record.
Regenerate the [index](DIAGNOSTIC-INDEX.md) from the repository root with
`python3 tools/env_inventory.py emit > SheepShaver/docs/DIAGNOSTIC-INDEX.md`, then verify with
`python3 tools/env_inventory.py check-generated`. That check proves exact rendering parity, not semantic
truth: review the source and reconcile superseded evidence when correcting a row.
The historical corrections below remain applicable where an older catalogue cell disagrees.

**Records cite anchors, not line numbers ([#2033](https://github.com/khawkins98/NewSheep/issues/2033)).** If you are used to `file:line`: the old
`source_file:line` column is now `source_anchor`, and `output_marker_source_file` holds a path.
Get the current line with `python3 tools/env_inventory.py where NS_NAME`.
Committed line numbers moved on nearly every PR that touched `ppc-cpu.cpp`, `ppc-jit.cpp` or
`main_unix.cpp`. Two such PRs then conflicted in these two files even when their code did not
overlap. An anchor has one of two forms:

- `path`: the control's quoted name occurs in that file's code.
- `path:symbol`: the C identifier occurs there. Use this when a helper or macro supplies the
  name.

A printer is anchored by `output_marker_source_file: path` plus the exact bracketed
`output_marker`, which must occur in that file's code near a printer call. `check`, or the
narrower `check-anchors`, fails when an anchor matches nothing. It also fails on an anchor that
does not parse to one file and at most one identifier, and on any leftover `path:LINE` pin.
Several matching sites all satisfy the same claim, and `where` lists all of them. A pass means
the token is present in code. It does not show that the site is reached at runtime.

If a branch older than [#2033](https://github.com/khawkins98/NewSheep/issues/2033) adds or edits a record, rebase it and take main's side of every
conflicting `instruments.yaml` hunk. Re-apply your own record in any form, then run
`python3 tools/env_inventory.py migrate-anchors` and `emit`. The migration is idempotent, and
it rewrites only the two anchor fields.

- **`NS_JIT_MEMDUMP` / `NS_JIT_MEMDUMP_AT` / `NS_JIT_MEMDUMP_PATH` — NOT a PC trigger.** The old
  cell says "Memory snapshot at a PC, to file"; it is not. `NS_JIT_MEMDUMP_AT=<positive seconds>`
  requests a **timer-based** dump of up to the first 16 MiB of `RAMBaseHost` at a legacy
  JIT or decode-cache interpreter check, and `NS_JIT_MEMDUMP_PATH` chooses its output; neither
  needs `NS_JIT_MEMDUMP=1`. The canonical post-publication lane is explicitly unsupported:
  its entry terminates a pending request with `[TIMED-RAM] UNMEASURED`, even before the threshold.
  This is a coverage refusal, not a zero-byte snapshot or a guest hang. Separately, `NS_JIT_MEMDUMP=1` augments the JIT stall-triggered ring dump and
  writes the fixed path `/tmp/ns_memdump.bin`.
  The separate stall writer is outside the timed-dump repair in [#1404](https://github.com/khawkins98/NewSheep/issues/1404).

  **Timed-dump contract (AArch64 JIT-enabled builds):** `[TIMED-RAM] ARMED` resolves a finite
  positive seconds value before engine selection. The interpreter here is the runtime-disabled
  JIT/fallback path in that build, not a claim about other compiled backends. The threshold uses the existing `jit_elapsed_s` clock, whose origin is its
  first call, not process launch. The supported legacy sites check time every 4096 dispatched
  blocks and act only at their five-second periodic boundary; no exact wall-time deadline is
  promised. `CHECK lane=...` is the first observed check in each supported lane; `DUE` names the
  actual check time, requested byte count and path. One request is shared across engine handoffs
  on its CPU owner thread. Another thread terminates it as unmeasured. Disabled means no output.

  `COMPLETE` requires the full requested `fwrite` count, no stream error and successful `fclose`;
  it reports actual bytes. Open, short-write, stream and close failures emit `FAILED` with the
  available errno/status fields, and may leave a partial file. Neither failures nor unsupported
  entry retry. The default path remains `/tmp/ns_memdump.bin`; use an absolute private path to
  retain evidence. This is raw backing, not a canonical guest-address view, atomic memory image
  or durable-storage guarantee. No exit handler copies live RAM and no shutdown receipt is
  guaranteed: arming without a later supported check or terminal receipt remains unmeasured.
  The retained [#1404](https://github.com/khawkins98/NewSheep/issues/1404) historical missing files do not gain a retroactive cause from this repair.
- **`NS_M18_TRACEDB_JIT_CAP`** is the hex entry capacity of the **fill-then-stop** native ring. A
  full raw capture reports `SATURATED` and the dropped count is **unknown** — it is not a
  maintained overflow count.
- **`NS_M18_TRACEDB_REGIONS`** — the record's `blind_to` cell already carries the corrected JIT
  inline limit (four, not two). Two further limits have no column: the separate **native
  prehistory** path supports 8 regions, and the routing sidecar requires its exact 2 windows. None
  of these is the writer-PC filter's own 1/2-range limit.
- **`NS_TEST_DATA_MMU` / `NS_TEST_DATA_MMU_OUT`** now cover more than the canonical-data family:
  per-family lexical authority with the owning runners `run-data-mmu.sh` and
  `run-native-vector.py` under `jit-test/`. `native-vector`
  exercises the two exact native sites (25 supported cases plus one explicit interpreter
  exclusion) with the genuine `NS_VEC_GATE` armed. The `vector-unavailable` and vector-restart
  families' runners were retired in [#2210](https://github.com/khawkins98/NewSheep/issues/2210) step 2; their glue fixture setup remains until the
  research route is deleted, unexercised by any target. Neither qualifies authentic OS recovery
  or the pending native/post-publication combination. Markers gain `VECTOR-UNAVAILABLE-RAW`.
- **`NS_TEST_TRAMP_ROM=<path>` is a test-harness input, not an emulator gate ([#1239](https://github.com/khawkins98/NewSheep/issues/1239)).** It has no
  record because `SheepShaver/src/machine/test_*` is deliberately out of `env_inventory`'s
  shipping-source scope. It points `test_trampoline_loader` at a NewWorld Trampoline ROM; without
  it the loader test returns **2 (skip)**, so the `machine` gate silently certifies having scanned
  nothing — the reason `<repo-root>/tools/gates.sh` now resolves it per-gate via
  `sheep resolve rom-newworld` and scopes it to the machine gate only (`MACHINE_ENV`). The
  release-baseline guard refuses it as an ambient control, so it must be injected for that one gate
  rather than exported. Companion `NS_TEST_TRAMP_ROM_CHECKSUM` pins the expected image. There is no
  runtime marker; `gates.sh` prints a NOTE if it is already set in your environment.

### QEMU post-return trail ([#1300](https://github.com/khawkins98/NewSheep/issues/1300))

`NS_QEMU_VM_POSTRET_TRAIL=1` is a read-only, default-OFF companion to
`NS_QEMU_VM_SELECTOR_CENSUS=1`; without the census it prints `UNARMABLE` and
measures nothing. It reuses `vm_postret_trail.h`, retaining 4096 consecutive-distinct
raw `r24` fetch samples for four occurrences each of selector 3 pages `200fc` and
`200fd`. Those predicates belong to the measured 512 MB photoshop-medium oracle
arm; they are not universal survey endpoints. The first 128 samples per occurrence
also retain live 16-byte windows. Extra matching calls overflow visibly via `seen`
versus `capacity`; no replacement occurs.

Read `SUMMARY` (in-band steps and post-DONE edges), `OCC answer_observed`, caller
and landing overflow, and return-inexact/failed counters first. `answer_observed=0`
is an unmeasured answer even if the shared struct prints its default `ans=0`.
Return pairing uses the existing relaxed first-edge convention; consult the
`NS_QEMU_VM_RET_TRACE` exact subset before interpreting answers. A landing residual
compares raw fetch positions with stack return addresses, not canonical 68k PCs.
`ptch-address-window` means only membership in the original authenticated address
extent; per-occurrence prefix revalidation and live bytes do not prove an unchanged
allocation or every byte of a code object.

The [#1300](https://github.com/khawkins98/NewSheep/issues/1300) post-return byte comparator (`ss-vm-postret-compare.py`) was retired in [#3646](https://github.com/khawkins98/NewSheep/issues/3646).
Campaign recipes and measured limits remain in
[`I1300-QEMU-POSTRET-TRAIL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1300-QEMU-POSTRET-TRAIL.md).

## Product Ps selection rendering

`NS_RAGE128_MONO_INVERT32` uses the latched graduated machine policy: NewWorld
default-on, explicit `0`/`off`/`false`/`no` disables it. The consumer is bound only
for Rage128Ps execution with the existing mapped framebuffer aperture. Exact
GUI `f2550610`, ROP55, zero brush alignment, supported xRGB surface state and
authored valid scissor are required. The complete bounded rectangle batch is
validated before mutation. Bitmap phase follows screen coordinates; set bits
invert all four pixel bytes, so repeating a draw can restore the original bytes.
Unknown GUI, unsupported alignment, tiling and R100 remain refused.

This is a rendering path, not an observer or CPU/MMU coherence repair. Focused
sink/device controls do not establish live drawing, lifecycle or all-six golden
acceptance. Historical R32 receipts belong to the preserved research source.


## Product foreground and shutdown evidence

`NS_UI_FOREGROUND_SNAPSHOT=1` additionally requires an explicit
`ownership:foreground-v1` request. Current/front Process Manager identity is
checked around serialization; missing identity, copied READ refusal or nonce
mismatch is unavailable authority, never a healthy empty desktop. See
[UI-INTROSPECTION.md](UI-INTROSPECTION.md#qualified-foreground-snapshots).

Shutdown input uses qualified current application/window evidence. The bounded
readiness predicate retains DialogRecord and modality checks; missing or empty
menus alone cannot establish Finder readiness or permission to type. A successful
UI witness does not prove authentic POWERDOWN/RESET, owned-process cleanup or
timing acceptance; those require the original journey receipts.

### Exact retry-line owner index

The default-on retry-line index (`NS_JIT_RETRY_LINE_INDEX` unset or literal `1`)
replaces mode-2
candidate enumeration only for physical `[00f15920,00f15940)`. Literal `0` opts
out to the historical selector; malformed values conservatively opt out too. It remembers at
most 32 metadata owners by their full compiled source span. Insertions and
same-PC replacements refresh membership, unlink removes it, and every full or
metadata-only flush clears it. Overflow or invalid owner identity refuses the
lane before any victim mutation and uses the existing selector for the whole
metadata lifetime. Aliases, other intervals, and other modes retain the existing
selector. Victim nullification, chain revocation, raw-PC chain fallback, and
cache write/flush behavior are unchanged. This does not reuse translations,
ignore guest icbi/isync, or establish permission/architectural safety of reuse.
`NS_JIT_INVALIDATION_SHADOW_AUDIT=1` compares actual block and chain identities
against the exhaustive oracle. `NS_TEST_JIT_RETRY_LINE_INDEX=1` adds private
native-fetch generated-code cases to the existing chain-invalidation fixture;
it is not an installation or speed acceptance test.

Selection-only opt-in source `df8afc049` passed the full 17/17 task-observer
suite, including native generated-body/chain shadow fixtures. Separate actual
Mac OS9.2.2 installer observations recorded153.932 metadata visits/invalidation
call OFF versus6.392 ON (about24-fold fewer visits). This is an aggregate work
counter, excludes empty leader probes, and is not an installer speed percentage;
windows/work differed, both were operator-censored and CPU cost was unmeasured.
Runtime index hit/fallback/overflow frequency was unmeasured. The default-on
candidate requires its own gate and authentic guest validation before landing;
this entry does not change golden lifecycle acceptance.

## Exact retry-tail body reuse (default on)

`NS_JIT_RETRY_TAIL_REUSE` unset or literal `1` admits only four exact complete ordinary-RAM
leader bodies at `00f15924`, `00f15928`, `00f15934`, and `00f1593c`. Every
compiler-consumed word, current source byte, primary-RAM fetch view, cache
generation, body owner and emission/shadow context must match. Both incoming
and outgoing chaining are suppressed for those bodies. Normal guest
invalidation still restores incoming chains and makes the entry unreachable;
a later ordinary compiler miss alone may revive a still-valid certificate.

This product extraction has no SC reuse or SC incoming-dispatch option and
changes no guest MMU/memory route. It defaults on; literal `0`, empty and malformed
values opt out. Other invalidation
ranges, changed source/backing/context, canonical fetches, metadata/cache
rollover and observers with per-incarnation dependencies refuse reuse.
`NS_TEST_JIT_RETRY_TAIL_REUSE=1` is a private asset-free native fixture, not a
guest launch policy. Actual CPU-applied `retryTail` phase counters distinguish
constructors, revivals and refusals per leader; endpoint context snapshots do
not establish interval stability or guest timing acceptance.


### Optional exact retry-SC retained body

`NS_JIT_RETRY_SC_REUSE` defaults on for the bounded ordinary-RAM `00f1591c`
route only for compiler-consumed words `3800fffd,44000002`. Unset or literal
`1` requests it; explicit `0`, empty and malformed values opt out. Guest invalidation and incoming
chain restoration still happen; a later admitted compiler miss rechecks the
complete source, RAM view, generation, emission context and metadata owner.
Detailed observer modes that embed per-compilation owners refuse reuse.

`NS_JIT_RETRY_SC_INCOMING_DISPATCH` independently defaults on (unset or literal
`1`; explicit `0`, empty and malformed values opt out) and suppresses incoming direct
chains and publication backpatch to this one target, without shortening its
two-word body. Other targets retain ordinary chaining and invalidation. The
shipping tail certificate and its single caller ICOUNT charge are unchanged.
Neither control changes MMU, vector memory routing, or the SC interpreter exit.

With the lightweight phase ledger, frozen `retrySc` counts actual exact-source
constructors even with reuse off, successful revivals, and refusal events.
Refusals include an absent certificate at invalidation; they are not guest
faults. START/STOP are CPU-applied, with active, disabled or saturated counts
reported as unmeasured/null. Counts describe compiler events, not executions,
installer speed, or expected decompressor behavior. The native fixture
`jit-test/run-retry-sc-reuse.py` covers source/context/generation refusal,
actual caller/SC interpreter state and RAM parity, and armed ICOUNT. Guest
performance and lifecycle qualification remain separate.

## Native endpoint map for host samples

`NS_JIT_NATIVE_MAP_SNAPSHOT=/owned/run/native-map.json` copies the current live,
complete LEGACY JIT block extents at CPU-thread phase START and STOP. Enable
`NS_JIT_PHASE_LEDGER=1` for the existing RPC phase controls, then START, wait for
its ACK, sample, STOP and wait for its ACK. Normal exit writes only the last
phase's copied values; another START discards both previous endpoints. Missing
STOP remains active/UNMEASURED. For a bounded experiment ending with operator
SIGTERM, also launch with `NS_TERM_DUMP=1`: the existing dedicated sigwait thread
runs the dump chain safely, and this JIT-init dump is registered after the
DUMP-DONE barrier. Wait for STOP ACK, send TERM to the exact leased emulator PID,
and wait for the map output and DUMP-DONE before cleanup. Plain SIGTERM uses the
default signal disposition and may leave no map; SIGKILL also produces no dump.
Missing output is UNMEASURED, not an empty owner map.

Both endpoint buffers are bounded by the physical `JIT_BC_POOL` (524288 slots),
allocated only when armed. The flag does not enable detailed profiling, record
compiles, keep code alive, change rollover, or enable canonical-JIT authority.
Keep the older `NS_JIT_NATIVE_MAP` off: its lifetime capture has different cache
policy and cannot certify a sample from a previous reset.

Each endpoint records the requested epoch, CPU capture epoch and *previously*
published applied epoch: the mailbox ACK is published after the callback.
Exit also records the actual requested/applied mailbox epochs and phase state;
the reader refuses an unacknowledged STOP or a newer pending request.
Captured arena base/end/write cursor constrain aligned native extents; guest PCs
are aligned and live block instruction counts must be 1..512 (the production
PPC_JIT_AARCH64_MAX_BLOCK_INSNS bound). Malformed live owners invalidate the map.
Each init resets arming and both copies, including armed-to-unarmed reuse.
Generation values bracket each pool copy. `captureBeginNs` and `captureEndNs`
use CLOCK_MONOTONIC and bracket each copy. Both endpoints must identify the same
CPU thread. The sampler must use `time.clock_gettime_ns(time.CLOCK_MONOTONIC)`
(or `sample_clock_ns()` from the reader module), not assume Darwin
`time.monotonic_ns()` shares that domain. Sample start must follow START copy
end, and sample stop must precede STOP copy begin. The
reader at `e2e/sse2e/native_phase_map.py` requires frozen RPC endpoints, exact
START/STOP epochs, stable matching generation, live pools, valid extents, no
overflow, and a sample window contained within those monotonic timestamps.
Automatic boundaries are emitted but refused by that reader.

The caller must bind PID and monotonic sample times to the exact slot lease and
loaded binary; this JSON alone does not establish process identity. Unioning
endpoint extents can identify persistent and newly compiled owners. Overlapping
conflicting owners and addresses absent from both copies remain UNKNOWN;
transient and canonical bodies are explicitly outside coverage. A mapped address
identifies its block's guest PC and static instruction count, not a retired guest
instruction, CPU cost fraction, or installer speed improvement. Capture itself
adds bounded checkpoint work; a sample must begin after the START ACK.

### Bounded copy-call endpoint snapshots

`NS_COPY_CALL_OBSERVE=1 NS_COPY_CALL_CANONICAL=/absolute/external/file`
selects the first unique 64-byte source-content match at authenticated ROM
BlockMove entry `500f4e20/2c850080`. The external resource must match the
compiled SHA256 and exact6022-byte extent. `NS_COPY_CALL_HEADER16=1` instead
requires the pinned6038-byte header+resource asset, admitting signed offsets
from -16. Proprietary bytes stay external. Default OFF emits no native hook
code. ON flushes native register residence and can perturb observer timing.

Only counts129..65536, disjoint nonoverflowing operands, registered RAM and
16384 eligible probes are covered; snapshots cap at848 bytes. A64 legacy and
canonical emission and interpreter dispatch use exact instruction hooks.
There is no second observer callback inside `jit_interp_one`. PRE_RETURN at
`500f5080/4d820020` requires taken CR0.EQ; `500f5098/4e800020` is unconditional.
It observes bytes before the return, without claiming successful completion.
The paired read-only CPU/PML/walk/payload bracket authenticates each endpoint;
architectural PA is not evidence of backend stores. First match may be benign.
Mapping ABA, exclusivity, actual writer, arbitrary page-prefix copies and pure
guest nonlocal exits are unmeasured. MSR commits invalidate pending selection.
Missing/truncated payload rows must refuse endpoint qualification even when a
summary phase exists. Live guest observer effect remains UNRUN.

`NS_TEST_COPY_CALL_HOOK=1` is a private admitted `NS_TEST_JIT` fixture seam:
its rows prove callback execution at synthetic coordinates only. It must be
absent from guest decision arms, along with opcode fixtures and diagnostic
replay/oracle modes. It can arm the existing trace ring at fixture startup to
observe real bridge C records without a second model callback.

The successor accounting emits six fixed `COUNTERS` rows at terminal summary,
keyed by run nonce, actual `ns_m18_vm_shadow_active_flag != 0` at callback
admission, and lane (0 emitted native callback, 1 interpreter dispatch, 2 other).
This flag partition is an observation, not proof of a particular MMU route.
Counters preserve cheap rejection reasons, eligible attempts after the unchanged
16384 cap, prefilter/full/endpoint provider statuses, prefix zero/duplicate/unique,
entry custody and model refusal/match. Status array positions are
ObservedConsistent, Unavailable, Incoherent, Changed, InvalidExtent, PageCap,
ReadCap, OutputCap, OutputFailure, BackendFailure, and unknown. Status categories
retain existing return values; they do not identify a more specific provider
branch. Endpoint attempts are counted in their own actual phase/lane cell.
`conserved=1` checks accounting identities, not endpoint or guest health.
These histograms cannot reconstruct phase/status history in earlier aggregate
receipts, and neither reset nor reserve the probe budget across publication.

Run the bounded owning callback/accounting controls manually with
`python3 SheepShaver/src/machine/test_copy_call_counters.py --mutations --ubsan`.
They extract the production callback and script provider outcomes with the real
selection model; they qualify counter wiring, not translation authority, native
emitted hooks or guest behavior. The provider and native hook suites own those
separate contracts. No additional guest reads or selection are introduced.

### Bounded physical write observation ([#2313](https://github.com/khawkins98/NewSheep/issues/2313))

`NS_LOWMEM_WRITE_OBS_END=01000000` covers physical `[0,0x01000000)`, including the
NK window, when `NS_LOWMEM_WRITE_OBS` is armed. Unset keeps the original exclusive
`00eff000` bound and original output. Strict parsing and refusal receipts are in
[the instrument catalogue](DIAGNOSTIC-INDEX.md); usage is under
[Physical write observer range](#physical-write-observer-range).
The per-page report is sparse (only starting pages with hits); the byte bitmap
clips cross-end spans safely and can cover subsequent pages without assigning
those pages another hit. Widening coverage adds no writer lane and does not replace
`NS_M18_NK_WINDOW_GUARD` for flat/legacy-JIT inline stores. `consulted` certifies
only its whole-run/pre-bomb counter window, not arbitrary later NK-page windows.

The armed WOBS summary also survives controlled CPU fatal sites that pass through
`ns_fatal_exit_dumps()` ([#2312](https://github.com/khawkins98/NewSheep/issues/2312)), independently of `NS_FATAL_EXIT_DUMPS`; see
[the registry contract](#dump-registry--the-exit-dump-census-2026-09-04). This
report preservation adds no writer lane or NK-page liveness witness and does not
establish arbitrary fatal/signal safety.

### Ordered keyboard phase accounting (default off)

`NS_INPUT_PHASE_RUN=<32 lowercase hex characters>` initializes a bounded SDL3/VNC
hardware-ADB observer. It does not enable the lifetime per-edge key trace. Send
`NS-INPUT-PHASE/1 <run> begin <positive transaction> -` as ClientCutText over the
**same** connection that submits the transaction's genuine keyboard events. After
its original semantic observation, send `end <transaction> <endpoint SHA256>` in
that schema. `cancel <transaction> -` refuses without compensating input.
`SheepShaver/tools/diagnostics/input_phase.py` builds controls and checks receipts; these are
observer controls, never clipboard contents or guest keyboard events.

The existing VNC control owner pushes checked SDL user markers. The real SDL3
consumer snapshots A/E/D/O/R/P, valid hardware keyboard Talk polls (including empty
polls), reset epoch, held matrix and ordinal under `mouse_lock`; receipt writing
follows unlock. Source key records and consumer watermarks share fixed storage
(4096 records, 64 markers, 32 phases, 32 lifetime client identities). Exhaustion
and the first failure latch permanently; no overwrites, good-sample wait or retry
occurs. Failed pushes, unknown/filtered translations (including Caps Lock), foreign
VNC/local input, wheel-to-key conversion, held/pending edges, reset/lane changes,
wrap, disconnect, cancellation and shutdown-incomplete refuse measurement.

This narrow observer admits one exclusive serialized keyboard phase. Same-client
pointer-only Count navigation is counted separately and preserves its existing
input behavior; any additional keyboard observation contaminates the interval.
Consumed begin requires an empty, nonheld hardware lane. End is S1 after the
original genuine Count reading and before further keyboard input, linked by the
SHA256 of a retained semantic packet. Both marker receipts are mandatory. A failed
or missing marker is not an ACK, a zero, or permission to change the workload.
The snapshot API refuses pre-init/post-exit. SDL2 and unavailable VNC lack this
ordered consumer and cannot qualify it.

The endpoint adapter must use the pinned real `numeric_reader.read_frame` result
and `validate_bracket`, original frame and before/after Process/WP/Dialog/Controls,
nonces/ticks and exact live lease/custody. The generic packet factory checks
**association**, not external authenticity. Preserve the actual-reading and its
numeric mismatch before applying any expected-count refusal. Existing combined
Copy/Paste Count spans cannot certify individual Copy completion; a distinct
registered genuine producer is still required for that claim. No live adapter or
guest acceptance is established by offline fixtures.

Window identities are `deltaA = deltaE + deltaO` and
`P0 + deltaE = deltaD + deltaR + P1`; successful accounting additionally requires
intended/source/consumer/ADB counts equal, overflow/reset zero, P0=P1=0 and a
positive Talk delta. Talk dequeue is host reply assembly, not downstream delivery
or application completion. No guest mechanism, repair, timing equivalence or
performance claim follows. Added observer bookkeeping has unmeasured enabled cost;
disabled paths use a cached gate, with no per-edge observer printing or new timers.

## Bounded lodr candidate-view scalar custody

`NS_M18_LODR_VALUE_JOURNAL=1` retains RAW_DATA at the original successful
normal selected-pointer scalar return and shadow copied-buffer endpoints. Only
literal `1` arms; unset, `0` and malformed values register no exit report and
capture no guest context. The observer never resolves a second pointer, rereads
backing, widens the arena planner or changes guest registers/routing.

The first existing checked CheckLoad `lodr` / ID-as-passed `-16385` tuple pins
one patch view of at most 4096 bytes. Its allocator-derived extent is a filter,
not logical resource length. The boundary is `vCheckLoad-emulop` or the native
shared funnel with direct/index/template provenance UNKNOWN. The master target,
handle and selected payload host pointer are observation identities; `view_epoch`
is not handle lifetime. Resource return/file/extent/lifetime, engine identity,
68k instruction semantics and producer remain UNKNOWN.

Sampling uses dynamic candidate-relative intervals `[+7a8,+7b4)`, sibling
`[+6ba,+6c0)` and `[+83a,+84a)`. These coordinates admit RAW_DATA only, not
BSR semantics or instruction fetch. Complete actual scalar operands are kept
when they straddle a sampling interval. The first filtered candidate-coordinate return (call or sibling)
pins CPU/depth/publication and starts the first three subsequent successful
signed PPC halfword loads overlapping the current detached tail. Their order is
access sequence, not a proved transfer target sequence. Correlated rows retain
raw decoder/register arguments and RD/RA after the existing assignments.
`rb_field_index` is the raw opcode bits 11..15 and
`old_gpr_at_rb_field` is the corresponding GPR snapshot. For D-form loads the
executing `operand_D` uses the signed immediate, so those two fields are not the
effective input operand `b`. Decode the retained word for that immediate; the
recorded EA is the actual address computed by the instruction.

`value_origin=successful-vm-do-read-return` and
`bytes_origin=derived-from-returned-scalar-endian-contract` identify normal
accessor returns; displayed bytes are derived from that retained value using
`vm.hpp`'s big-endian normal-accessor contract. Shadow rows separately identify
`bytes_origin=original-copied-buffer`, copied routes and selected pointers. No
pointer is dereferenced by the journal. Architectural PA remains unmeasured;
`geometry_pa` is publication geometry, not a load translation receipt.

Caps are fixed: 32 buffer/commit rows, 16 context events and four control rows,
with no overwrite. Controls require the same reported view/window/CPU/depth:
sibling returns in the pinned candidate window, and separately the first two
BODY copied halfwords. BODY controls certify only the shadow-copy route. Missing
controls preserve positive RAW_DATA but cannot certify negatives. A missing
candidate reports `CANDIDATE-VIEW-NOT-OBSERVED`; an unseen load is never zero.
Canonical, MMIO, flat `vm_read_memory`, split, reverse, native JIT and bulk lanes
remain explicitly missing. Generic scalar context does not establish live
coverage of the native interpreter bridge.

A second candidate boundary (even identical), publication/geometry change,
context replacement/mismatch, cap or failed snapshot/output freezes/refuses
capture while guest serving continues. Busy snapshots print rows UNPRINTED and
latch refusal for subsequent writers. An absent summary or failed output is
UNPRINTED, not an empty journal. Successful release/move/resize APIs remain
uninstrumented; unchanged coordinates cannot authenticate continued lifetime.
`test_lodr_value_journal.py` extracts the production adapter, read endpoints and
PPC register assignments with synthetic backing/routing. It establishes source
custody contracts only; no guest boot, VM, game or performance claim follows.

## Original Resource Manager Read endpoints (v02.28, default off)

`NS_LOADER_READ_OBSERVE=1` observes the exact media-v02.28 **68k interpreter
instruction-table route**, including PPC execution by the host AArch64 JIT.
It does not cover the ROM's 68k dynamic recompiler, a native-PPC Resource Manager,
other original Read sites, or cache/preloaded-resource bypass. No matching issue
means `UNSUPPORTED-LANE` in the summary, not zero resource reads.

The read-only callbacks run before PPC table instructions `680d0010` (Read A002),
`680d0018` (Write A003), and `680b0040` (the first Read continuation, BRA6008).
Runtime admission checks NewWorld/paged/v02.28, exact instruction-fetch bytes,
engine/dispatch words, original ROM/PB-builder bytes, selected table address and
prefetched `r24/r27`. This is not a general `r24-2` conversion. `500667b2` is a
shared Read/Write/SetEOF continuation and its ResErr store has not executed at the
first Read continuation. The older C5 GPCH-FILEIO comparisons cannot supply this
seam: their containing function excludes ROM PCs before reaching those checks.
Its unrelated guard remains unchanged.

With the observer admitted, `NS_LOADER_READ_ADMISSION_REASON=1` adds a
separate default-off `[LOADER-READ-ADMISSION]` stream naming only the first
failed outer clause: family, supplied PPC opcode, r29, r27, CPU context, or code.
It preserves the original short-circuit order and reads; all later predicates
remain **UNMEASURED**. Context/code reasons do not classify their inner checks.
The independent budget is 16 attempts, with printed/lost/capped/output-failed
status in its own summary; no supplemental row prints after the original
bucket's 128-row cap. Missing/failed summary delivery is UNPRINTED. These
counters do not change original rows, caps, refusal or pairing. The stream is
silent unless both settings are literal `1` and instruction replay is disabled;
a synthetic positive cannot identify an earlier runtime refusal or serving authority.

An issue freezes the original PB, frame, buffer, requested count, refnum,
position mode and position; negative/overflowing signed counts or file positions
are refused. Issue `ioActCount` and `ioResult` are **UNKNOWN**.
Return rows preserve original request fields alongside actual count, PB result,
D0, separately labeled return position and `ResErr_before_store`. A003 is excluded.
Nested Read or Write, reused PB metadata/frame, execute-scope/context change,
observed DR exception transition, overflow, unreadable or disagreeing serving
views refuse pairing. PML mutation generation is a refusal signal, not mapping
or allocation authority. The guest buffer is never sampled or modified.

Rows are `READ-RAW`, with `reason=COMPLETE`, `SHORT` or `ERROR`; zero requested and
zero actual with success is COMPLETE, while zero actual for a nonzero request is
SHORT. `request_continuity=UNKNOWN` and `pairing=guarded-endpoints-only` remain
explicit: numeric frame/register matches cannot exclude all nonlocal guest
transfers or interrupted reuse. No `READ-COMPLETE` claim is promoted from these
raw endpoints. Resource/type/ID, file/fork incarnation, handle/master and
`lifetime=UNKNOWN` remain unknown. An invocation token is never an allocation
token or a same-allocation producer/consumer proof.

Two independent buckets reserve 64 admitted issues and 128 detail attempts each:
original requested count 58192, and all other counts. Selection precedes I/O and
means **count only**, never `gpch/999` identity. Other startup reads cannot exhaust
the 58192-byte reserve. Caps and output failure are sticky per bucket, preserve
loss accounting, and change later visible returns to `READ-RAW-INCOMPLETE`.
Temporal phase remains UNKNOWN. The summary retains pending/refused/completed
and per-bucket/per-PPC-lane emitted/lost totals;
`issued = completed + refused_after + pending`, and `rows = printed + lost`.
An absent or failed summary is UNPRINTED. Neither silence nor the reserve's lack
of an admitted request establishes resource absence. Observer cost and live
production reachability are UNMEASURED; no guest allowance is granted here.

Host checks: `test_ns_loader_read_observer` calls the production body with checked
synthetic views; `test_loader_read_observer.py` checks independent PB declarations,
ROM bytes (set `NS_LOADER_READ_ROM` to the retained decoded image), and wiring.
`make -C SheepShaver test-loader-read-hooks` executes an explicit asset-free native
fixture with the real callback, then deliberately clobbers ABI-volatile GPR/SIMD
and NZCV state and compares complete register dumps off/on. Its private
`NS_TEST_LOADER_READ_NATIVE=1` path requires literal `NS_TEST_JIT=1` and the declared
test program (five source words plus appended BLR in legacy; six including the
return sentinel in canonical). Dirty GPR/CR cache state is exercised in both
compilers; dirty FP cache is exercised in legacy only. Canonical dirty FP cache,
chaining and live runtime admission remain UNMEASURED. Nonzero architectural
FP/VR sentinels are compared in both engines. The fixture supplies no authentic
ROM/PB admission or guest I/O.

- **`NS_TEST_NATIVE_GUARD`** selects scalar, fault, split-span, real-mode, BAT and prior-alias controls only
  inside the validated, process-isolated `NS_TEST_DATA_MMU=gate-off` fixture.
  The owning runner is `jit-test/run-native-guard.py`. It runs synthetic scalar
  programs through the interpreter and both JIT compilers, using fresh PTE state
  and callback counters; unsupported families and missing authority stop before
  I/O. It supplies no normal-boot enablement, actual guest mapping or persistence
  witness. See [native route](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CORE99-NATIVE-ROUTE.md).

- **`NS_TEST_OFCI_CPU`** selects `getprop`, `exit`, `exit-warm`,
  `exit-warm-chain` or `exit-cycle` only inside validated, process-isolated
  `NS_TEST_DATA_MMU=gate-off`. `jit-test/run-ofci-cpu.py` uses the actual OF
  SHEEP entry, strict marshaller and closed CPU RAM provider, with explicit
  interpreter/compiler/cache witnesses. Exit is consumed only after outer
  execute returns; poison continuation is positively executed during warmup
  and preserved at terminal exit. Its backend refuses NVRAM data/persistence.
- **`NS_TEST_NATIVE_OWNER`** selects `durable`, `queue` or `probe` only in the
  validated native-guard fixture. It composes the actual durable owner, native
  byte device and single worker with the CPU seal/pump hooks. Synthetic seeds
  and real Store/reopen checks establish one operation only. Queue checks job
  submission before shutdown can hide a missing post-write pump. Probe checks
  denied/RAM/literal-EA-to-RAM cases retain firmware ownership and zero guest
  device I/O. Neither fixture establishes ROM, hardware map, factory provenance,
  normal runtime binding or a product boot. See [CPU RAM provider](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CORE99-CPU-MEMORY.md).

## WP3 CPU-contract experiment (default off)

`NS_CONTRACT_TRIPWIRE=1` also arms `[WP3-ARENA-CENSUS]` at READY and exit.
The shadow-base and canonical-direct rows are separate cumulative counts of
native arena **attempts**, split by read/write and intersection with the forge
window and EDP page. Intersections use effective addresses at instrumented arena
PCs; aliases at other effective addresses, other PCs, interpreter accesses and
DMA are outside these rows even if they reach the same backing page. `LIVE`
witnesses activity in the named cumulative lane, not a phase-local or system-wide
count. A fault or retry can repeat an attempt; these rows do not establish
completed operations.
Host fixtures check canonical counter arithmetic, and exercise the canonical
scalar terminator's EMU and NATMEM direct read/write arms with the observer on
and off. They force the observer's PC admission and use private host backing;
they do not establish production admission, slow-arm behavior or live coverage.
A zero direction with `witness_*=UNMEASURED`, a non-zero `refused_sites`, or an
unverified exit snapshot cannot certify an absence. The tripwire interlocks the
WP3 trap latch so the slow trap-leg helper observations remain reachable; this
is an instrumented arm, not a default-path timing result. K3/K4/K7/K9 rows count
visits and eligible comparisons, while K10's reset-word and launch-PC rows
cover only those named fields, not all K10 reconciliation.


`NS_WP3=no-dec-ipl-copy` suppresses only the DEC-seam IPL halfword writes and their copied
logs. It leaves the comparison, direction decision, actual-read history, RFI transport and
interrupt-delivery rules intact. Startup caches the stage set and prints `[WP3] stages=...`.
Unset or empty selects the defaults documented in the [diagnostic index](DIAGNOSTIC-INDEX.md).
Unsupported, empty-list or duplicate stages and the retired `NS_WP3=none` refuse startup.
Combining `no-dec-ipl-copy` with effectively armed `NS_M18_EDP_REDIRECT` refuses because its census
describes actual copies; `=0` is off. The receipt establishes policy, not lane liveness.

Stage 1 qualified as a default-off experiment on universal 9.2.2 / v02.28 /
Coherent Memory / guest VM off / private installed disk, through authenticated
app use and clean guest Shut Down. `NS_CONTRACT_TRIPWIRE=1` supplies comparison
rows and forces native sysregs through bridges. Match instrumentation between
arms and keep separate normal lifecycle checks. See the [stage plan and falsifier](../../docs/planning/2026-11-13-CPU-CONTRACT-UNIFICATION.md#stage-1-stop-the-dec-seam-level-copy-ns_wp3no-dec-ipl-copy).

NewWorld's shared interrupt line presents an already pending interrupt after an
EE rise in `mtmsr` or `rfi` and at the 2-to-1 execute return. Under
`NS_USE_JIT=0` a depth-1 EE rise uses the first post-instruction poll, after the
next PC or aligned RFI target is committed. The cached interpreter ends a block
early only when the opcode publishes an exact EE edge. With the JIT enabled,
these opcode edges keep the existing TRIGGER promotion. A pending 2-to-1 return
queues TRIGGER, including returns without a historical hook. The tagged deeper
returns keep their existing post-restore kicks. The existing poll gives terminal
unwind priority and owns exception entry.
The `mtmsr` riser still latches passively. An explicit `NS_WP3` list selects the remaining
diagnostic stages. The resolved list includes `line` even if the input omits it.

`NS_WP3_LINE_WITNESS=1` emits cumulative `[WP3-LINE]` tables from the CPU owner at
READY, Shut Down request, and authentic power-off exit. EE-rise rows identify the
architectural setter caller and depth, with a separate count of pending sources.
Old-kick rows count actual posts by site and depth. The 2-to-1 return rows
distinguish sites with a historical post-restore hook from newly covered sites.
Their pending sample is taken at the decrement. A pending sample there does not
prove the source was still pending after restoration. Line-post rows record the
armed mode's HANDLE and TRIGGER publications.

Backstop rows distinguish deferred EE, wall-clock DEC and instruction-count DEC.
The exact atomic flag publication can see an already-set TRIGGER or HANDLE.
Even if the old word lacks both bits, an independent producer can set TRIGGER
before promotion or while HANDLE is pending. Those writes share one bit and the
poll keeps no producer identity. Backstop counters therefore report posts and
overlap at publication with delivery attribution marked ambiguous. The isolated
synthetic backstop test controls all other producers and checks a real DEC delivery
through the same flag poll. It does not assign a producer to any runtime delivery.
`make -C SheepShaver test-wp3-line` checks the SRR0 delivery boundary in the JIT,
forced interpreter, and interpreter ring without booting a guest.

The host once-per-edge latch prints `[EXC] host-irq: edges= consumed= host_only= with_pic=
deasserts= pending=` at exit, and the same counters with `phase=ready` at READY, whenever
`NS_NW_HOST_IRQ` armed the source ([#3258](https://github.com/khawkins98/NewSheep/issues/3258), WP3 stage 4 part one). `host_only + with_pic =
consumed`. `with_pic` means the OpenPIC output level was also set at the poll that took the
latch's receipt. It does not show that the same `SetInterruptFlag` event raised that level,
or that the PIC alone would have delivered at that boundary. Kicks the latch causes without
a delivery are not counted.

The shared exception-entry writer (`apply`) for D1–D7 is now permanent alongside `line`
([#3269](https://github.com/khawkins98/NewSheep/issues/3269)); explicit `NS_WP3=` lists may still include `apply` for compatibility. It keeps the
architectural MSR callbacks before the handler PC write. See the
[host coverage and live witness limits](../src/machine/wp3-stage3/README.md#qualification-after-stage-2).

`NS_WP3_BRIDGE_COUNTS=1` arms a separate AArch64 JIT observation at startup. The
`[WP3-BRIDGE]` summaries count entries to `powerpc_cpu::jit_interp_one` by decoded
mnemonic. At the JIT phase mailbox START and STOP, subtract the matching PID's
cumulative `profile-start` row from its `profile-stop` row. Pair them with the adjacent
`[JIT-BRIDGE-FORMS]` rows and the applied mailbox epochs. The form rows give the
record-form subset of each vector compare mnemonic and CPU-thread nanoseconds.
Subtract the record subset from its mnemonic total to recover the ordinary form.
READY also publishes the forms row. See the [receipt format and liveness criteria](../src/machine/wp3-stage3/README.md#inline-bridge-witness).

Default stage resolution also enables `trap-latch` and `rfi-latch` ([#3116](https://github.com/khawkins98/NewSheep/issues/3116)/[#3220](https://github.com/khawkins98/NewSheep/issues/3220)/[#3237](https://github.com/khawkins98/NewSheep/issues/3237)/[#3398](https://github.com/khawkins98/NewSheep/issues/3398))
alongside permanent `line` and `apply` ([#3269](https://github.com/khawkins98/NewSheep/issues/3269)); `NS_WP3=no-dec-ipl-copy,line,apply,trap-latch` is
the `rfi-latch`-off rollback. Two additional redirect stages sit on `NS_WP3`:

- **Stage 6 (`edp-one-page`, `[WP3-EDP]`):** opt-in via `NS_WP3=...,edp-one-page` on exact
  `v02.28`, Coherent Memory, 256 MiB, and guest VM off, and auto-armed under Coherent VM-on across
  base-zero 128/256/512 MiB (`[WP3] auto-armed stage=edp-one-page reason=coherent-vm-on`). Redirects
  the single EDP page at republish (`[WP3-EDP] ARMED`, `ACTIVE`, `JIT-DATA-FILL`, `REFUSED`,
  `FAIL-STOP`), fills the existing JIT data cache on translated misses while keeping the redirect tail
  on fallback lanes, refuses legacy `NS_M18_EDP_REDIRECT=1`, and seals `rfi-latch` to
  `mode=one-page` ([#3398](https://github.com/khawkins98/NewSheep/issues/3398)).
- **Stage 8 (`irp-one-page`, `[WP3-IRP]`):** default-off opt-in via `NS_WP3=...,irp-one-page`
  ([#2927](https://github.com/khawkins98/NewSheep/issues/2927)/[#2871](https://github.com/khawkins98/NewSheep/issues/2871)), requiring Coherent Memory (`ns_xlate_armed != 0`). Redirects the 4 KiB forge IRP
  page `[0x68ff4000,0x68ff5000)` to `live_irp` across XLATE JIT data misses
  (`[WP3-IRP] JIT-DATA-FILL gen=... direction=... pc=... r24=...`), interpreter data accesses
  (`[WP3-IRP] INTERP-DATA`), and host C++ accesses (`[WP3-IRP] HOST-DATA`), resets across same-PID
  Restart (`[WP3-IRP] RESET gen=... prev_live_irp=...`), and prints `[WP3-IRP] SUMMARY gens=...
  live_irp=... active=... jit_fill_r/w=... jit_straddle=... interp_hits=... interp_straddle=...
  host_hits=... host_straddle=...`. Leaves OldWorld, `newclassic`, and `ns_m18_sysinfo_publish`
  untouched.

## Bounded independent CPU fixture

`jit-test/pragmatic-differential.py` owns `NS_TEST_PRAGMATIC=1`,
`NS_TEST_PRAGMATIC_STATE` and `NS_TEST_PRAGMATIC_MEMORY`. See the
[driver contract](../jit-test/PPC-DIFFERENTIAL.md).
Its private adapter drives the real legacy compiler and `jit_interp_one` handlers;
`PRAGMATIC-BLOCK` reports entry/exit PCs, static PPC/native lengths, actual counted instructions and
inline bridge calls, and `PRAGMATIC-STATE` reports the exact terminal state.
The bridge observer is installed only for this fixture and cleared before teardown.
These positive witnesses apply to synthetic CPU execution only, never canonical IJIT,
runtime dispatch, a boot, MMU, FP/VMX or device serving. A silent/missing receipt is
UNMEASURED. No new shipping default is selected.

### Raw DEC entry and immediate return witness ([#3256](https://github.com/khawkins98/NewSheep/issues/3256))

`NS_WP4_DEC_FRAME=<fresh-nonzero-16-lowercase-hex-nonce>` is default off.
On the installed universal 9.2.2 / exact v02.28 / Coherent Memory / guest VM-off
private-clone arm, it observes accepted DEC at the existing 13 listed arena PCs.
It adds no polls, stimulus, delivery route, RFI interlock or forced interpreter range.
Eight attempts per site (104 total) never refill on restart.

`[WP4-DEC-FRAME]` joins raw interrupted integer state before publications, the
actual current-SPRG3+0x24 selected target, actual WP3 entry readback, that handler's
first observed boundary, actual fast/slow RFI operands and immediate committed
PC/MSR/register readback before interrupt presentation. The executed RFI is the
execution endpoint; a handler boundary alone is not evidence of execution.
CPU/register owner, depth one and the existing non-restored TLS scope serial
remain required throughout; an identical-value competing applier entry still
invalidates custody before writes. No gate changes fast-RFI eligibility.

`status=same-context-immediate-commit-observed` requires readable and unchanged
live KDP/active TCB/ContextBlock serving identities plus the interrupted PC.
It reports observed identity equality, not a restore-operand chain or task-lifetime
proof. Changed/unreadable identities stay unmeasured. `register_policy=unmeasured`
always: raw GPR/LR/CTR/CR/XER/MSR differences cannot borrow EXT's CR or XER rules.
An actual DEC QEMU oracle is still required. This does not prove physical 0x900
execution, native chain interiors, continuous/full handler execution, floating or
vector preservation, postcommit execution, guest/app health, or exhaustive poll
coverage. Installed-medium, fresh nonce and complete run/output custody are external.

Output is bounded to 1457 rows, each below 1024 bytes. Detected sink failure closes
the recorder; complete retained output and run custody must be authenticated
externally. Unset emits no observer JIT words and performs no observer guest reads.
Asset-free production extraction controls run through `test_wp4_dec_frame`; these
controls do not qualify a Mac OS guest result.

### WP4 observers (default off, [#3117](https://github.com/khawkins98/NewSheep/issues/3117) and [#3256](https://github.com/khawkins98/NewSheep/issues/3256))

Alongside `NS_WP4_DEC_FRAME` above, the remaining WP4 controls are all default off and scoped to
exact `v02.28` / Coherent Memory:

- **`NS_WP4_EXT_TRIAL`** (`=1` / `=control` four-shot, `=sustained` / `=sustained-control` full-run):
  with guest VM off, WP3 `apply`, split low-mem, and XLATE active (and no VM shadow published), `=1`
  and `=sustained` route eligible depth-1 external interrupts through physical `0x500` via `[WP4-EXT]`;
  `control` modes keep stock delivery with matched guard/sampling budgets. Blind to DEC/other classes,
  native chains, and arena PCs lacking an entry poll.
- **`NS_WP4_EXT_FOLLOW`** (`=1..64`): with `NS_WP4_EXT_TRIAL=sustained` or `sustained-control`,
  retains a sustained sample's `[WP4-EXT] follow` trace across the next `N` boundary calls on a
  same-context arena return (prints `follow-begin`, `follow`, and `follow-end` on limit, second EXT,
  exception entry, or RFI). Invalid values print `[WP4-EXT] follow REFUSED` during early startup.
- **`NS_WP4_ARENA_POLL`** (`=1` with `NS_WP4_EXT_TRIAL=sustained`; `=count` with either sustained mode):
  emits block-entry `spcflags` polls at 13 listed arena block starts (`[WP4-ARENA-POLL] armed`,
  `poll-emitted`, `phase-end`) or only counts/samples them in `count` control mode; refuses
  non-v02.28, `NS_M18_GUEST_VM_OFF=0`, or published VM shadow with `[WP4-ARENA-POLL] REFUSED`.
- **`NS_WP4_EXT_CONTEXT`** (`=1`) and **`NS_WP4_EXT_PATH_CENSUS`** (`=1`, requires `NS_WP4_EXT_CONTEXT=1`):
  observe sustained physical EXT returns under `[WP4-CONTEXT]` (up to 128 different-destination
  returns joining operand/ContextBlock/KDP/TCB/RFI physical readbacks) and `[WP4-PATH]` (512
  attempts classifying `00f24478`/`00f2448c`/`00f24520` loads and PC/SP suppliers).
- **`NS_WP4_PROGRAM_EXC`** (`illegal`, `privileged` comma list) and **`NS_WP4_PROGRAM_WITNESS`**
  (`<16-lowercase-hex-nonce>` + single `NS_WP4_PROGRAM_EXC` cause + unset WP3): `[WP4-PROGRAM]` raises
  7400 program exceptions (`SRR1` `0x00080000`/`0x00040000`) to `KDP+0x37c` (with `privileged`
  keeping sysregs on the interpreter bridge); `[WP4-PROGRAM-WITNESS]` emits a single-attempt
  pre-delivery and post-commit join (`[WP4-PROGRAM-WITNESS] attempt=1 nonce=...`).

## Nov-2026 architecture, JIT, and diagnostic instruments

- **`NS_ARCHITECTURE`** (product setting; default `coherent`; `newclassic` selects [#2851](https://github.com/khawkins98/NewSheep/issues/2851) New Classic;
  `routed` is retired in `#2871 Phase C / #3509 / #3510`): `[ARCHITECTURE] SELECTING architecture=coherent`
  followed by final `[ARCHITECTURE] architecture=coherent source=default|env|pref rom=... vm=... xlate=requested`.
  Unrecognized values (including retired `routed`) log `[ARCHITECTURE] REFUSED value ...` and fall back
  to unset (`coherent`); a build without New Classic logs `[ARCHITECTURE] REFUSED architecture=newclassic`
  and exits 2.
- **`NS_M18_XLATE`** (`1` set automatically by `coherent`; explicit `0` or unrecognized values refuse):
  live Coherent Memory software TLB (`guest_tlb.h` / `guest_data_mmu_live.cpp`) plus XLATE HLE accessor
  and legacy-JIT inline data-TLB mirror (`[XLATE] REQUESTED / ARMED / LOW-ALIAS ACTIVE /
  VM-SHADOW DECLINED / FAIL-STOP / REPORT`). Startup refuses `NS_M18_BLUE_VIEW` or `NS_M18_EDP_REDIRECT=1`
  with `[XLATE] REFUSED`.
- **`NS_M18_GUEST_VM_OFF`** ([#1897](https://github.com/khawkins98/NewSheep/issues/1897), [#3451](https://github.com/khawkins98/NewSheep/issues/3451) scoped default): unset/empty resolves `guest-controlled`
  inside Coherent VM-on's scope (NewWorld, exact `v02.28`, Coherent/XLATE, base-zero 128/256/512 MiB
  with real NK entry, no legacy EDP redirect, no RAM producer probe) and `hybrid` outside it; `0`
  forces `guest-controlled`; any other value pins `hybrid` (used by timing, A/B, benchmark, and
  observer lanes). Emits `[VM-STATE] policy=... source=...` and `[VM-STATE] state=...` (plus
  `[VM-STATE] decision=declined` when `hybrid` declines a VM-ON disk).
- **`NS_JIT_DR0_KEEP_COMPACT`** and **`NS_JIT_MSR_HOIST`** ([#3174](https://github.com/khawkins98/NewSheep/issues/3174), both default ON `1`; literal `0`
  opts out): `NS_JIT_DR0_KEEP_COMPACT` replaces the 14-instruction legacy `MSR[DR]=0` keep tail on
  non-arena blocks without armed lanes (`[DR0-KEEP-COMPACT] armed=...` and `REPORT armed=... sites=...
  refused_arena=... refused_lane=...`); `NS_JIT_MSR_HOIST` hoists `PPCR_MSR` into `W12` once after
  entry polls in blocks with `>= 2` memory ops (`[XL-MSR-HOIST] armed=...` and `REPORT armed=...
  blocks=... sites_saved=... reloads=... refused=...`).
- **`NS_GUEST_SAMPLER_DIR`** ([#3040](https://github.com/khawkins98/NewSheep/issues/3040) / [#3450](https://github.com/khawkins98/NewSheep/issues/3450), default off; existing absolute directory arms at JIT
  init / first compile; selftest `NS_TEST_JIT_GUEST_SAMPLER=1|loop`): passive Mach suspend sampler
  every 2.5–4.5 ms recording host PC/LR, up to 16 stack frames, and 68k `r24` (`GsR24Span`), while
  keeping `[JIT-FASTPATH] state=LIVE` and `NS_JIT_CONTENT_REUSE=1`. Uses `CLOCK_UPTIME_RAW` and
  `PROC_PIDTHREADCOUNTS`, logging `[CYCLE-SAMPLER] armed schema=4 ...` and `terminal schema=4 ...
  valid=1` and writing `.bin` / `.threads.bin` / `.meta.tsv` / `.symbols.tsv`.
- **`NS_ALTIVEC_FALLBACK_CENSUS`** ([#3239](https://github.com/khawkins98/NewSheep/issues/3239) Phase 1, default off; exact `1` arms): dynamic per-form census
  over all 172 AltiVec forms reaching `jit_interp_one` with zero hot-path allocation or JIT overhead
  when off (`[ALTIVEC-CENSUS] armed version=1`, `phase=...`, `top rank=...`, `unknown_op4`). Blind to
  native NEON, `NS_USE_JIT=0`, whole-block fallbacks, and XLATE data-miss slow exits bypassing `jit_interp_one`.
- **`NS_SAVEREC_DEPTH`** and **`NS_SAVEREC_RETURN`** ([#2927](https://github.com/khawkins98/NewSheep/issues/2927) WP1, default off; exact `v02.28` only):
  `NS_SAVEREC_DEPTH=1` (or `=0xECB`) reads physical NATMEM `[ECB+0xE8]`/`[ECB+0xEC]` at DEC/EXT/sc/program
  deliveries (`[SAVEREC-DEPTH] ARMED`, `WARN depth=N > 2`, exit `verdict=LIVE|NOT-LIVE hist:...`); paired
  with `NS_SAVEREC_RETURN=1`, `[SAVEREC-RETURN] ARMED ecb=...` joins pre/post physical occupancy and
  unwound `sp`/`lr`/`next` at the covered arena release target (`6806e474`/`6806e478`/`6806e488`/`6806c40c`).
- **`NS_EXC_RATE_SAMPLE`** ([#3218](https://github.com/khawkins98/NewSheep/issues/3218), default off; `=1` arms): prints `[EXC-RATE] ARMED` at setup and
  `[EXC-RATE] t_ns=... dec=... sc=... program=... ext=... sec_wr=... nap_s=... guest_s=...` at most once
  per host second from the 4096-C-dispatch cadence using `CLOCK_UPTIME_RAW`, with no observer bit set.
  Blind to sub-second bursts and `NS_USE_JIT=0`.
- **`NS_NK_MEMRETRY_CENSUS`** ([#1621](https://github.com/khawkins98/NewSheep/issues/1621) Q7 / [#1970](https://github.com/khawkins98/NewSheep/issues/1970), default off; `=1` arms): partitions prepared DSIs by
  fault-PC bucket (`first_level_vec` `500f50f4`/`500f5108`, `vec_leaf` `[00f17e20,00f18620)`, `scalar_leaf`
  `[00f158f8,00f15edc]`, `other`), tracks 4 KiB DAR refault counts, NK landmark calls per lane, and
  interpreted vector-leaf loads/stores; emits `[NK-MEMRETRY-Q7] ARMED` / `NOT-ARMED` and exit `DSI`,
  `HANDLER`, `FAULT-PC`, `LANE`, `INTERP-VEC-LEAF`, `PAGES`, and `VERDICT` (`NON-MEASUREMENT` unless both
  `first_level_vec` DSIs and vector-leaf executions are nonzero).

### Explicit OS 9.3 setup startup policy (#409)

`NS_OS93_STARTUP=installer` retains the launcher's CD bootpath on a cold
launch when NVRAM selects a hard disk. A same-process guest Restart honors
that selection so the companion can restart onto the installed target.
During the installer session, Shared Folders stay disconnected to leave
one writable destination. The next normal launch uses the saved roots.
`NS_OS93_STARTUP=installed` retains the launcher's system bootpath instead of
following the stale kindless StartLib `@1:6` selection after unit reordering,
including when unit 1 contains an optical disc or another hard disk. Both
modes preserve a legitimate CD choice such as `@1:8`. Unset or unknown values
leave existing startup behavior unchanged. The policy reads NVRAM without
changing its bytes and does not establish installation readiness.

The local verification recipe (UNRUN live after this change) is:

```sh
python3 SheepShaver/e2e/run_os93_guest_install.py \
  --iso /path/to/universal-922.iso --disc /path/to/companion-bundle \
  --out /path/to/new-evidence --display sheepstation
```

Use a new evidence directory for each run. Add `--existing /path/to/stopped.dsk`
to clone an existing target and skip Apple's installer. Use `--display rage128`
for the shipping Rage 128 adapter settings; the default keeps the proven
SheepStation Display lane. The runner sets the startup flags explicitly,
allows 900 seconds for Apple's copy phase within a 1200-second session, then
checks guest Restart, an empty-optical cold start, and an occupied-optical cold
start using the same native NVRAM. Each cold start authenticates Finder and
launches the installed application. Every lane checks real installed file
forks after authenticated shutdown before printing PASS. Live guest acceptance
and final gates remain maintainer work.
