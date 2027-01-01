#!/bin/bash
# Run a command in a throwaway copy of the clean macOS 26 virtual Mac. No window, no clicks.
# Guide: docs/dev/VIRTUAL-MAC.md
#
#   throwaway-mac.sh [--copy HOSTFILE]... [--shot OUT.png] [--fetch GUESTPATH:HOSTDIR]...
#                    [--timeout SECS] [--keep] [--name NAME] -- 'shell command'
#
# --copy puts files in the guest's ~/in/. The exit code is the guest command's, except:
#   90 refused or could not start   124 --timeout expired
#   91 the command succeeded, but a picture, a --fetch or deleting the copy failed
# The copy is always deleted on exit unless --keep is given (then delete it with: --delete NAME).
# Guest login: lume / lume, which is lume's own default (also the sudo password).
# LUME, CLEAN, MIN_FREE_GB, LOG_DIR and LOCK (tests only) override the defaults below.
set -euo pipefail
export LUME_TELEMETRY_ENABLED=false LUME_UPDATE_CHECK=false
LUME=${LUME:-/opt/homebrew/bin/lume}; CLEAN=${CLEAN:-sheep-clean-macos26}; MIN_FREE_GB=${MIN_FREE_GB:-30}
HERE=$(cd "$(dirname "$0")" && pwd); RUNLOGS=${LOG_DIR:-$HOME/Library/Logs/throwaway-mac}; mkdir -p "$RUNLOGS"
NAME=throwaway-$(date +%H%M%S)-$$; COPIES=(); FETCHES=(); SHOT=; KEEP=0; TMO=3600
die() { echo "throwaway-mac: $*" >&2; exit 90; }
remove() { [[ $1 == throwaway-* ]] || die "refusing to delete '$1': not a throwaway-* copy"
  "$LUME" stop "$1" --timeout 20 >>"$RUNLOGS/$1.log" 2>&1 || true
  "$LUME" delete "$1" --force >>"$RUNLOGS/$1.log" 2>&1; }
while (($#)); do case $1 in
  --copy) [[ -e $2 ]] || die "no such file: $2"; COPIES+=("$2"); shift 2;;
  --fetch) FETCHES+=("$2"); shift 2;;
  --shot) SHOT=$2; shift 2;;
  --timeout) TMO=$2; shift 2;;
  --keep) KEEP=1; shift;;
  --name) NAME=throwaway-${2#throwaway-}; shift 2;;
  --delete) remove "$2"; exit 0;;
  --) shift; break;;
  *) die "unknown option $1";;
esac; done
(($#)) || die "no command given (put it after --)"
[[ -x $LUME ]] || die "lume not found at $LUME (brew install lume)"
free=$(df -g /System/Volumes/Data | awk 'END{print $4}')
((free >= MIN_FREE_GB)) || die "only ${free} GB free, need ${MIN_FREE_GB}"
# From the check below until the copy shows as running, only one script may pass: two copies with
# one machine identity must never run together. The kernel drops this lock if the script dies.
exec 9>"${LOCK:-/tmp/throwaway-mac-$UID.lock}"
/usr/bin/python3 -I -c 'import fcntl; fcntl.flock(9, fcntl.LOCK_EX | fcntl.LOCK_NB)' 2>/dev/null \
  || die "another throwaway-mac.sh is starting a virtual Mac; one at a time"
running=$("$LUME" ls --format json 2>/dev/null | /usr/bin/python3 -I -c '
import json,sys
t=sys.stdin.read(); v=json.loads(t[t.index("["):])
print(" ".join(x["name"] for x in v if x.get("status")=="running"))')
"$LUME" get "$CLEAN" --format json >/dev/null 2>&1 || die "no clean image named $CLEAN; see docs/dev/VIRTUAL-MAC.md"
[[ -z $running ]] || die "a virtual Mac is already running ($running); one at a time"
LOG=$RUNLOGS/$NAME.log
soft() { echo "throwaway-mac: $*" >&2; ((rc)) || rc=91; }  # never hides the command's own failure
cleanup() { rc=$?; if ((KEEP)); then echo "kept: $NAME" >&2; else remove "$NAME" || soft "could not delete $NAME, see $LOG"; fi; exit $rc; }
"$LUME" clone "$CLEAN" "$NAME" >"$LOG" 2>&1 || die "clone failed, see $LOG"
trap cleanup EXIT
# A clone gets a new machine identifier, which can bring Setup Assistant back. Give the copy the
# clean image's identifier; safe because only one virtual Mac runs at a time (checked above).
ID=$("$LUME" get "$CLEAN" --format json 2>/dev/null | /usr/bin/python3 -I -c '
import json,sys
t=sys.stdin.read(); v=json.loads(t[min(i for i in (t.find("["),t.find("{")) if i>=0):])
v=v[0] if isinstance(v,list) else v
print(next(v[k] for k in v if k.lower().replace("_","")=="machineidentifier"))')
"$LUME" set "$NAME" --machine-identifier "$ID" >>"$LOG" 2>&1 || die "could not pin machine identifier, see $LOG"
"$LUME" run "$NAME" --no-display --detach --no-audio-device --no-clipboard-device --log-file "$LOG.vm" >>"$LOG" 2>&1 9>&- || die "start failed, see $LOG"
exec 9>&-
g() { "$LUME" ssh "$NAME" --timeout "${T:-60}" "$@" 2>>"$LOG"; }
end=$((SECONDS + 300)); until T=10 g true >/dev/null; do ((SECONDS < end)) || die "no ssh after 300 s, see $LOG and $LOG.vm"; sleep 4; done
end=$((SECONDS + 120)); until [[ $(T=10 g "stat -f %Su /dev/console") == *lume* ]]; do ((SECONDS < end)) || die "no desktop login after 120 s"; sleep 3; done
g "mkdir -p ~/in" >/dev/null
for f in ${COPIES[@]+"${COPIES[@]}"}; do "$LUME" cp "$f" "$NAME:/Users/lume/in/$(basename "$f")" --timeout 0 >>"$LOG" 2>&1 || die "copy failed: $f"; done
before=$(wc -c <"$LOG"); set +e; T=$TMO g "$*"; rc=$?
# lume reports its own time limit as exit 1, like any failing command; only the log tells them apart.
if ((rc)) && tail -c +$((before + 1)) "$LOG" | grep -q 'SSH operation timed out'; then
  echo "throwaway-mac: your command did not finish in $TMO s; its output is lost" >&2; rc=124
fi
for p in ${FETCHES[@]+"${FETCHES[@]}"}; do "$LUME" cp "$NAME:${p%%:*}" "${p#*:}" --timeout 0 >>"$LOG" 2>&1 || soft "fetch failed: $p"; done
[[ -z $SHOT ]] || /usr/bin/python3 -I "$HERE/guest_screen.py" "$NAME" shot "$SHOT" >&2 || soft "no picture: $SHOT"
exit $rc
