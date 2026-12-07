#!/usr/bin/env python3
"""Static contract checks for the bounded ATI public-resolution client."""

from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
OBSERVER = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
CLIENT = (ROOT / "src/video.cpp").read_text()


def require(source: str, fragment: str, purpose: str) -> None:
    if fragment not in source:
        raise AssertionError(f"missing {purpose}: {fragment}")


checks = [
    (OBSERVER, "NS_M18_ATI_RESOLUTION_CHAIN=1 requires NS_M18_ATI_MODE_CENSUS=1",
     "positive-control dependency"),
    (OBSERVER, "enum { ATI_MODE_CENSUS_MAX = 128 }", "bounded retention"),
    (OBSERVER, "e.pb + 0x16, &e.resolution_flags", "public resolution flags"),
    (OBSERVER, "e.previous == kFindFirst", "first-resolution sentinel"),
    (OBSERVER, "e.previous != expected_previous", "predecessor-link validation"),
    (OBSERVER, "e.mode == kNoMore", "terminal sentinel"),
    (OBSERVER, "s_ati_mode_census_calls == s_ati_mode_census_returns",
     "call/return integrity"),
    (OBSERVER, "VideoGetATIResolutionProbeSnapshot(&host)", "same-call join"),
    (OBSERVER, "unjoined_host_rows == 0", "joined-return verdict"),
	(OBSERVER, "e.length == 70175u && e.hash == 0x9f83b725u", "exact Pk PEF identity"),
	(OBSERVER, "VideoJoinATIResolutionNDRVEntry(host.sequence", "stable DoDriverIO join"),
    (OBSERVER, "INCOMPLETE -- no public-ID mapping is licensed", "no-forge verdict"),
    (CLIENT, "static bool service_ati_resolution_chain(void)", "task-time client"),
    (CLIENT, "diagnostic_ati_live.load(std::memory_order_acquire)", "post-takeover gate"),
    (CLIENT, "kResolutionChainCap = 64", "strict call cap"),
	(CLIENT, "VideoSetATIResolutionNDRVIdentity", "loader-resolved installed identity"),
	(CLIENT, "CallMacOS5(uint32,", "direct installed NDRV call"),
	(CLIENT, "ati_resolution_probe_snapshot.sequence,", "direct target transaction join"),
	(CLIENT, 'resolution_flags == 0xa5a5u ? "UNWRITTEN"', "unwritten flags no-forge marker"),
	(OBSERVER, "exact-Pk direct-call verdict is authoritative", "non-contradictory inner-hook zero"),
	(CLIENT, "kStatusCommand", "sourced Status command"),
	(CLIENT, "kImmediateIOCommandKind", "sourced immediate return contract"),
	(CLIENT, "exact_identity_entries != 1", "exact identity required per call"),
	(CLIENT, "if (complete && target_seen)", "licensed-ID detail gate"),
	(CLIENT, "WriteMacInt32(info + csDisplayModeID, 0x35u)", "bounded video-parameter ID"),
	(CLIENT, "WriteMacInt16(info + csDepthMode, 130u)", "bounded relative depth"),
	(CLIENT, "direct_status(cscGetVideoParameters", "direct video-parameter query"),
	(CLIENT, "direct_status(cscGetModeTiming", "direct timing query"),
	(CLIENT, 'else strcpy(page_count, "UNKNOWN")', "unwritten page-count refusal"),
	(CLIENT, 'else strcpy(bounds, "UNKNOWN")', "unwritten bounds refusal"),
	(CLIENT, "catalogRefresh=%s", "catalogue refresh provenance"),
	(CLIENT, "joined=%u noSwitch=1", "read-only detail summary"),
    (CLIENT, "WriteMacInt32(info + csPreviousDisplayModeID, previous)", "predecessor walk"),
    (CLIENT, 'failure = "public-ID cycle"', "cycle refusal"),
    (CLIENT, "mode == kDisplayModeIDNoMoreResolutions", "terminal-only completion"),
    (CLIENT, "if (service_ati_resolution_chain())", "resize suppression"),
]

for source, fragment, purpose in checks:
    require(source, fragment, purpose)

# Slice exactly the body of service_ati_resolution_chain: from its signature to
# its own closing brace, the first "}" alone at column 0 after the signature.
# Why: the old slice ran to the next service_dynamic_mode, which grew to take in
# service_native_ati_resize and service_confirmed_console_resize. Those switch
# modes on purpose (#2834), so the no-switch check failed on a function it was
# never meant to judge (#2998). Ending at a named later function would rot the
# same way. This bounds only this one function: it does not prove that helpers
# it calls avoid mode switches.
client_tail = CLIENT.split("static bool service_ati_resolution_chain(void)", 1)[1]
client_end = client_tail.find("\n}\n")
if client_end < 0:
    raise AssertionError("cannot find the closing brace of the resolution client")
client_body = client_tail[:client_end]
if "cscSwitchMode" in client_body or "call_dm_set_display_mode" in client_body:
    raise AssertionError("resolution client must not switch modes")
if client_body.count("direct_status(cscGetVideoParameters") != 1:
    raise AssertionError("video-parameter query must remain singular")
if client_body.count("direct_status(cscGetModeTiming") != 1:
    raise AssertionError("mode-timing query must remain singular")

print(f"PASS: ATI resolution-chain source contract ({len(checks)}/{len(checks)})")
