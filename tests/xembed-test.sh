#!/bin/bash
# Legacy (XEmbed) tray applications: dock, get a place in the bar, receive clicks, leave cleanly.
#   tests/xembed-test.sh ./nema-panel
# Needs: Xvfb, xdotool, xwininfo, a C compiler.

set -u

PANEL=$(readlink -f "${1:-./nema-panel}") || exit 1
HERE=$(cd "$(dirname "$0")" && pwd)

export DISPLAY=:96
export HOME=$(mktemp -d)
export XDG_RUNTIME_DIR=$(mktemp -d)
chmod 700 "$XDG_RUNTIME_DIR"

pass=0
fail=0
XP=
PP=
CP=

cleanup() {
    [ -n "${CP:-}" ] && kill "$CP" 2>/dev/null || true
    [ -n "${PP:-}" ] && kill "$PP" 2>/dev/null || true
    [ -n "${XP:-}" ] && kill "$XP" 2>/dev/null || true
    rm -rf "$HOME" "$XDG_RUNTIME_DIR"
}
trap cleanup EXIT

for t in Xvfb xdotool xwininfo cc; do
    command -v "$t" >/dev/null 2>&1 || {
        echo "missing tool: $t"
        exit 1
    }
done

chk() {
    if [ "$2" = "$3" ]; then
        echo "PASS  $1"
        pass=$((pass + 1))
    else
        echo "FAIL  $1: got '$2' want '$3'"
        fail=$((fail + 1))
    fi
}

wait_for_line() {
    file=$1
    pattern=$2
    attempts=${3:-30}
    i=0
    while [ "$i" -lt "$attempts" ]; do
        grep -q "$pattern" "$file" 2>/dev/null && return 0
        sleep 0.1
        i=$((i + 1))
    done
    return 1
}

click_client() {
    window=$1
    button=$2

    # Move to the centre of the embedded client. No --sync: it waits for the
    # pointer to *move*, so the second click (same place) stalls for ~15s and
    # the test client has exited by then.
    geometry=$(xdotool getwindowgeometry --shell "$window" 2>/dev/null) || return 1
    eval "$geometry"
    [ "${WIDTH:-0}" -gt 0 ] && [ "${HEIGHT:-0}" -gt 0 ] || return 1
    x=$((WIDTH / 2))
    y=$((HEIGHT / 2))

    xdotool mousemove --window "$window" "$x" "$y" || return 1
    sleep 0.2
    xdotool click --clearmodifiers "$button" || return 1
}

CLIENT=$XDG_RUNTIME_DIR/xembed_client
cc -O1 -o "$CLIENT" "$HERE/xembed_client.c" -lX11 || {
    echo "cannot build the test client"
    exit 1
}

Xvfb :96 -screen 0 1280x720x24 >/dev/null 2>&1 &
XP=$!
sleep 1.5

"$PANEL" --no-supervisor >"$XDG_RUNTIME_DIR/panel.log" 2>&1 &
PP=$!
sleep 2

OUT=$XDG_RUNTIME_DIR/client.out
"$CLIENT" 30 >"$OUT" &
CP=$!

if ! wait_for_line "$OUT" '^docked ' 40; then
    echo "FAIL  the application is told it is embedded: no dock notification"
    fail=$((fail + 1))
else
    line=$(grep '^docked ' "$OUT" | head -1)
    chk "the application is told it is embedded" "${line:+yes}" "yes"

    parent=$(sed -n 's/.*parent=\([0-9]*\).*/\1/p' <<<"$line")
    PANEL_WIN=$(xdotool search --name '^Nema Panel$' 2>/dev/null | head -1)
    chk "its parent is the panel window" "$parent" "$PANEL_WIN"

    h=$(sed -n 's/.*h=\([0-9]*\).*/\1/p' <<<"$line")
    chk "the panel resized it to its own icon size (it asked for 48x48)" "$([ "${h:-48}" != 48 ] && echo yes || echo no)" "yes"

    CLIENT_WIN=$(xdotool search --class XembedTest 2>/dev/null | head -1)
    visible=0
    if [ -n "$CLIENT_WIN" ] && xwininfo -id "$CLIENT_WIN" 2>/dev/null | grep -q 'IsViewable'; then
        visible=1
    fi
    chk "the icon is visible" "$visible" "1"

    if [ -n "$CLIENT_WIN" ] && click_client "$CLIENT_WIN" 1; then
        wait_for_line "$OUT" '^click button=1$' 50 || true
    fi
    chk "a click reaches the application" "$(grep -c '^click button=1$' "$OUT" 2>/dev/null || true)" "1"

    if [ -n "$CLIENT_WIN" ] && click_client "$CLIENT_WIN" 3; then
        wait_for_line "$OUT" '^click button=3$' 50 || true
    fi
    chk "a right click reaches the application" "$(grep -c '^click button=3$' "$OUT" 2>/dev/null || true)" "1"
fi

if [ "$fail" -ne 0 ]; then
    echo "--- diagnostics"
    echo "client alive: $(kill -0 "$CP" 2>/dev/null && echo yes || echo no)"
    xdotool getmouselocation 2>&1
    [ -n "${CLIENT_WIN:-}" ] && xwininfo -id "$CLIENT_WIN" 2>&1
    cat "$OUT"
    echo "--- screen"
    xwininfo -root 2>&1 | grep -E "Width|Height"
    echo "--- panel"
    xwininfo -name 'Nema Panel' 2>&1 | grep -E "Absolute|Width|Height"
    echo "--- panel log"
    cat "$XDG_RUNTIME_DIR/panel.log"
    echo "--- panel config"
    "$PANEL" ctl info 2>&1
fi

kill "$CP" 2>/dev/null || true
wait "$CP" 2>/dev/null || true
CP=
sleep 1
chk "the panel survives the application leaving" "$("$PANEL" ctl info >/dev/null 2>&1 && echo yes || echo no)" "yes"

"$PANEL" ctl quit >/dev/null 2>&1 || true
sleep 0.5
PP=

# The panel exits while an application is docked: the application must be
# released, not destroyed.
"$PANEL" --no-supervisor >/dev/null 2>&1 &
PP=$!
sleep 2

"$CLIENT" 6 >"$OUT.2" &
CP=$!
sleep 2
"$PANEL" ctl quit >/dev/null 2>&1 || true
sleep 1
chk "the application is released when the panel quits" "$(grep -c '^gone$' "$OUT.2" 2>/dev/null || echo 0)" "1"

kill "$CP" 2>/dev/null || true
wait "$CP" 2>/dev/null || true
CP=
kill "$PP" 2>/dev/null || true
wait "$PP" 2>/dev/null || true
PP=
kill "$XP" 2>/dev/null || true
wait "$XP" 2>/dev/null || true
XP=

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
