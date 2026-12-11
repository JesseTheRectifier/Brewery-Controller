#!/bin/sh
# Smoke test: brew-iod (sim) + brewd talk over the socket, and interlock S6 trips when brewd stops.
set -eu
BIN=${1:-build}
DIR=$(mktemp -d)
SOCK=$DIR/iod.sock
trap 'kill $IOD 2>/dev/null || true; rm -rf "$DIR"' EXIT

"$BIN/brew-iod" --sim --config config/site.example.json --socket "$SOCK" 2>"$DIR/iod.log" &
IOD=$!
sleep 1

timeout -s INT 4 "$BIN/brewd" --socket "$SOCK" -v 2>"$DIR/brewd.log" || true
sleep 6     # > IPC_HEARTBEAT_TIMEOUT_MS after brewd is gone

fail() { echo "FAIL: $1"; echo "--- brew-iod"; cat "$DIR/iod.log"; echo "--- brewd"; cat "$DIR/brewd.log"; exit 1; }
grep -q "brewd connected"           "$DIR/iod.log"   || fail "brewd never connected"
grep -q "S6 brewd heartbeat ok"     "$DIR/iod.log"   || fail "heartbeat never accepted"
grep -q "S6 brewd heartbeat lost"   "$DIR/iod.log"   || fail "S6 did not trip after brewd stopped"
grep -q "brew-iod mode sim"         "$DIR/brewd.log" || fail "brewd did not get hello"
grep -q "snapshot 2"                "$DIR/brewd.log" || fail "brewd got fewer than 2 snapshots"

kill -INT $IOD; wait $IOD || fail "brew-iod exited with an error"
[ ! -e "$SOCK" ] || fail "socket not removed on exit"
echo "smoke test passed"
