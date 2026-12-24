#!/bin/sh
# End-to-end test of the guard loop against a simulated sensor, in dry-run
# mode. Needs no hardware and no root, and never powers anything off.
set -u
BIN=${1:-./asus-vhpwrd}
DIR=$(mktemp -d)
SIM=$DIR/sim
LOG=$DIR/log
PID=
fail=0

cleanup() {
    [ -n "$PID" ] && kill "$PID" 2>/dev/null
    rm -rf "$DIR"
}
trap cleanup EXIT

expect() { # expect "description" "pattern": waits up to 5 s for the line, so a slow machine does not fail it
    n=0
    until grep -q -- "$2" "$LOG"; do
        n=$((n + 1))
        if [ "$n" -gt 50 ]; then
            echo "FAIL  $1 (no line matching: $2)"
            fail=1
            return
        fi
        sleep 0.1
    done
    echo "ok    $1"
}
refuse() {
    if grep -q -- "$2" "$LOG"; then
        echo "FAIL  $1 (unexpected line matching: $2)"
        fail=1
    else
        echo "ok    $1"
    fi
}

echo "8.0 8.0 8.0 8.0 8.0 8.0" > "$SIM"
"$BIN" -c /dev/null -n -o sensor=sim:"$SIM" -o interval=0.05 -o log_interval=1 \
    -o imbalance_samples=4 -o force_off_after=1 -o slow_interval=0.6 -o summary_interval=1 -o trip_log_dir="$DIR" 2> "$LOG" &
PID=$!

sleep 0.4
expect "starts and reports dry run" "DRY RUN"
expect "opens the simulated sensor" "monitoring simulated sensor"
refuse "healthy load logs nothing" "pin [1-6] at"

echo "8.0 8.0 8.9 8.0 8.0 8.0" > "$SIM"; sleep 0.4
expect "warns above the warn limit" "pin 3 at 8.90 A (warn limit 8.80 A)"
refuse "a warning is not a trip" "TRIP"

echo "8.0 8.0 8.0 8.0 8.0 8.0" > "$SIM"; sleep 1.4
expect "reports recovery" "back within limits"
expect "logs a periodic summary" "readings, 0 failed; peak pin 3 at 8.90 A, peak total 48.90 A"

echo "5.0 5.0 5.0 5.0 5.0 0.2" > "$SIM"; sleep 0.6
expect "warns on sustained imbalance" "imbalance: spread"
refuse "imbalance alone does not trip by default" "TRIP"

echo "8.0 8.0 8.0 8.0 8.0 8.0" > "$SIM"; sleep 0.3
echo "8.0 8.0 8.0 9.6 8.0 8.0" > "$SIM"; sleep 0.5
expect "trips on sustained overcurrent" "TRIP: pin 4 at 9.60 A (trip limit 9.20 A)"
expect "dry run does not power off" "DRY RUN: would run \"systemctl poweroff\""
if ls "$DIR"/asus-vhpwrd-trip-*.log >/dev/null 2>&1 &&
    grep -q "reason: pin 4 at 9.60 A" "$DIR"/asus-vhpwrd-trip-*.log &&
    grep -q "P4  9.60A" "$DIR"/asus-vhpwrd-trip-*.log; then
    echo "ok    writes a trip report with history"
else
    echo "FAIL  trip report missing or incomplete"
    fail=1
fi
[ "$(grep -c 'TRIP:' "$LOG")" = 1 ] && echo "ok    trips once, not every sample" ||
    { echo "FAIL  trip repeated"; fail=1; }

sleep 1.2
expect "escalates if the fault persists" "DRY RUN: would cut power now"

echo "8.0 8.0 8.0 8.0 8.0 8.0" > "$SIM"; sleep 0.3
expect "re-arms when the fault clears" "trip condition cleared"

# A fault that starts while polling slowly must still trip.
echo "1.0 1.0 1.0 1.0 1.0 1.0" > "$SIM"; sleep 0.8
echo "1.0 1.0 1.0 9.9 1.0 1.0" > "$SIM"
expect "trips from slow polling" "TRIP: pin 4 at 9.90 A"
echo "8.0 8.0 8.0 8.0 8.0 8.0" > "$SIM"; sleep 0.3

rm "$SIM"; sleep 0.6
expect "reports a lost sensor" "read failed"
expect "says when it is not monitoring" "NOT MONITORING"

kill "$PID"; wait "$PID"; rc=$?; PID=
expect "stops cleanly on SIGTERM" "stopped"
[ "$rc" = 0 ] || { echo "FAIL  exit status $rc"; fail=1; }

[ "$fail" = 0 ] && echo "simulation: all passed" || { echo "simulation: FAILED"; echo "--- log"; cat "$LOG"; }
exit $fail
