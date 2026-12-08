#!/usr/bin/env python3
"""Classify a measured 68k application's terminal path without editing guest state."""

import argparse
import re
import sys

KV = re.compile(r"([a-zA-Z0-9_]+)=([^\s]+)")
DECIMAL = re.compile(r"(?:0|[1-9][0-9]*)\Z")
HEX_WORD = re.compile(r"[0-9a-fA-F]{8}\Z")


def fields(line):
    """Return parsed fields and keys whose meaning is ambiguous."""
    row = {}
    duplicates = set()
    for name, value in KV.findall(line):
        if name in row:
            duplicates.add(name)
        else:
            row[name] = value
    return row, duplicates


def valid_decimal(row, *names):
    return all(DECIMAL.fullmatch(row.get(name, "")) for name in names)


def valid_display_record(row, *, result=False):
    required_hex = ("app0", "app1", "selector", "pc")
    if result:
        required_hex += ("result",)
    return valid_decimal(row, "seq") and all(
        HEX_WORD.fullmatch(row.get(name, "")) for name in required_hex)


def valid_exit_record(row):
    return valid_decimal(row, "hit") and all(
        HEX_WORD.fullmatch(row.get(name, "")) for name in ("app0", "app1"))


def valid_exception_record(row):
    if not valid_decimal(row, "seq", "vector"):
        return False
    if not all(HEX_WORD.fullmatch(row.get(name, "")) for name in (
            "app0", "app1", "fault_pc", "a7", "r6", "r7", "bpc")):
        return False
    return True


def valid_exception_vector_source(row):
    # Earlier records selected stale R7 at the prepush hook. Recomputing a
    # label cannot recover the events that biased selection omitted.
    vector = int(row["vector"], 10)
    return (row.get("vector_source") == "r6-format-vector-prepush" and
            int(row["bpc"], 16) == 0x6806d7cc and 2 <= vector <= 9 and
            (int(row["r6"], 16) & 0xffc) // 4 == vector)


def joined_display_transactions(events):
    """Return ordered request/result pairs, or None for a damaged stream."""
    joined = []
    pending = None
    previous_seq = -1
    for kind, ordinal, row in events:
        seq = int(row["seq"], 10)
        if kind == "request":
            # DisplayDispatch is synchronous: accepting another request before
            # its return would let a duplicate or lost result masquerade as a
            # complete transaction merely because the final counts balance.
            if pending is not None or seq <= previous_seq:
                return None
            pending = (ordinal, row)
        else:
            if (pending is None or seq != int(pending[1]["seq"], 10) or
                    row["selector"].lower() != pending[1]["selector"].lower()):
                return None
            joined.append((pending, (ordinal, row)))
            pending = None
            previous_seq = seq
    return None if pending is not None else joined


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("--app0", required=True, help="CurApName first guest word, hex")
    ap.add_argument("--app1", required=True, help="CurApName second guest word, hex")
    args = ap.parse_args()
    wanted = (args.app0.lower().removeprefix("0x").zfill(8),
              args.app1.lower().removeprefix("0x").zfill(8))
    summary = None
    exits, exceptions, requests, results, display_events = [], [], [], [], []
    malformed_exceptions = 0
    invalid_vector_records = 0
    invalid_vector_summary = 0
    malformed_display = 0
    malformed_summary = 0
    malformed_exits = 0
    with open(args.log, errors="replace") as fh:
        for ordinal, line in enumerate(fh):
            row, duplicates = fields(line)
            if "[EXIT-TO-SHELL-SUMMARY]" in line:
                # These lines are evidence schemas, not general log text.
                # Reject duplicate keys before choosing a value so a later
                # token cannot turn damaged output into a measured result.
                if (summary is not None or duplicates or
                        row.get("positive_control") not in ("PASS", "FAIL") or
                        not valid_decimal(row, "dm_lost", "exception_dropped")):
                    malformed_summary += 1
                summary = row
                if row.get("vector_source") != "r6-format-vector-prepush":
                    invalid_vector_summary += 1
                continue
            marker = next((name for name in (
                "[EXIT-TO-SHELL] hit=", "[APP-TERMINAL-EXCEPTION]",
                "[APP-DISPLAY-REQUEST]", "[APP-DISPLAY-RESULT]"
            ) if name in line), None)
            if marker is None:
                continue
            if duplicates:
                if marker == "[EXIT-TO-SHELL] hit=":
                    malformed_exits += 1
                elif marker == "[APP-TERMINAL-EXCEPTION]":
                    malformed_exceptions += 1
                else:
                    malformed_display += 1
                continue
            if marker == "[EXIT-TO-SHELL] hit=" and not valid_exit_record(row):
                malformed_exits += 1
                continue
            if (marker == "[APP-TERMINAL-EXCEPTION]" and
                    not valid_exception_record(row)):
                malformed_exceptions += 1
                continue
            if (marker == "[APP-TERMINAL-EXCEPTION]" and
                    not valid_exception_vector_source(row)):
                invalid_vector_records += 1
                continue
            if marker == "[APP-DISPLAY-REQUEST]" and not valid_display_record(row):
                malformed_display += 1
                continue
            if (marker == "[APP-DISPLAY-RESULT]" and
                    not valid_display_record(row, result=True)):
                malformed_display += 1
                continue
            pair = (row.get("app0", "").lower(), row.get("app1", "").lower())
            if pair != wanted:
                continue
            if "[EXIT-TO-SHELL] hit=" in line:
                exits.append((ordinal, row))
            elif "[APP-TERMINAL-EXCEPTION]" in line:
                exceptions.append((ordinal, row))
            elif "[APP-DISPLAY-REQUEST]" in line:
                requests.append((ordinal, row))
                display_events.append(("request", ordinal, row))
            elif "[APP-DISPLAY-RESULT]" in line:
                results.append((ordinal, row))
                display_events.append(("result", ordinal, row))

    if invalid_vector_records:
        print("APP_TERMINAL verdict=UNMEASURED reason=invalid-vector-records "
              f"source_status=INVALID-VECTOR count={invalid_vector_records}")
        return 2
    if invalid_vector_summary:
        print("APP_TERMINAL verdict=UNMEASURED reason=invalid-vector-summary "
              "source_status=INVALID-VECTOR")
        return 2
    if not summary or summary.get("positive_control") != "PASS":
        print("APP_TERMINAL verdict=UNMEASURED reason=missing-or-failed-positive-control")
        return 2
    # Malformed observer output is absence of evidence, not an application
    # result. Validate before conversion so damaged logs fail closed without a
    # traceback that callers could mistake for a product failure.
    if malformed_summary:
        print("APP_TERMINAL verdict=UNMEASURED reason=malformed-summary-records "
              f"count={malformed_summary}")
        return 2
    if malformed_display:
        print("APP_TERMINAL verdict=UNMEASURED reason=malformed-display-records "
              f"count={malformed_display}")
        return 2
    if malformed_exits:
        print("APP_TERMINAL verdict=UNMEASURED reason=malformed-exit-records "
              f"count={malformed_exits}")
        return 2
    joined = joined_display_transactions(display_events)
    if int(summary["dm_lost"], 10) or joined is None:
        print("APP_TERMINAL verdict=UNMEASURED reason=unjoined-display-transaction "
              f"requests={len(requests)} results={len(results)}")
        return 2
    if int(summary["exception_dropped"], 10):
        print("APP_TERMINAL verdict=UNMEASURED reason=dropped-exception-records")
        return 2
    if malformed_exceptions:
        print("APP_TERMINAL verdict=UNMEASURED reason=malformed-exception-records "
              f"count={malformed_exceptions}")
        return 2

    nonzero = [(n, r) for n, r in results if int(r["result"], 16) != 0]
    print(f"DISPLAY_MANAGER requests={len(requests)} results={len(results)} "
          f"nonzero_results={len(nonzero)}")
    last_exit = exits[-1][0] if exits else -1
    last_exception = exceptions[-1][0] if exceptions else -1
    error_before_exit = bool(nonzero and nonzero[-1][0] < last_exit and
                             results[-1][0] == nonzero[-1][0])
    if last_exception > last_exit:
        verdict = "EXCEPTION"
    elif exits and error_before_exit:
        # This is chronology only. The capture has no application-side branch
        # or data-flow join proving that the Display Manager result caused exit.
        verdict = "LATEST_DISPLAY_ERROR_PRECEDES_EXIT_TO_SHELL"
    elif exits:
        verdict = "DELIBERATE_EXIT_TO_SHELL"
    else:
        verdict = "UNMEASURED"
    print(f"APP_TERMINAL verdict={verdict} exit_hits={len(exits)} "
          f"exceptions={len(exceptions)} display_errors={len(nonzero)}")
    return 2 if verdict == "UNMEASURED" else 0


if __name__ == "__main__":
    sys.exit(main())
