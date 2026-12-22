#!/bin/bash
# Tray menu of an application indicator (dbusmenu). Needs: dbus-run-session, Xvfb, python3 with gi (Gio).
#   dbus-run-session -- tests/dbusmenu-test.sh ./nema-panel
# A fake application (tests/fake_sni.py) offers a menu; the panel must show it and send the click back.
PANEL=$(readlink -f "${1:-./nema-panel}"); HERE=$(cd "$(dirname "$0")" && pwd)
PY=${PYTHON:-python3}
export DISPLAY=:97 HOME=$(mktemp -d) XDG_RUNTIME_DIR=$(mktemp -d); chmod 700 "$XDG_RUNTIME_DIR"
LOG=$XDG_RUNTIME_DIR/fake.log; pass=0; fail=0
chk(){ if [ "$2" = "$3" ]; then echo "PASS  $1"; pass=$((pass+1)); else echo "FAIL  $1: got '$2' want '$3'"; fail=$((fail+1)); fi; }
labels(){ "$PANEL" ctl info | sed -n 's/.*labels=//p'; }
Xvfb :97 -screen 0 1280x720x24 >/dev/null 2>&1 & XP=$!; sleep 1.5
"$PANEL" --no-supervisor >/dev/null 2>&1 & PP=$!; sleep 2
"$PY" -I "$HERE/fake_sni.py" "$LOG" & FP=$!; sleep 2
"$PANEL" ctl sni-click 0 3 >/dev/null; sleep 1.5
chk "entries: mnemonics stripped, separator, toggle, submenu, hidden skipped, disabled kept" "$(labels)" "Open Window|-|Mute*|More  >|Quit later|Quit"
"$PANEL" ctl menu-pick 3 >/dev/null; sleep 0.5
chk "submenu has Back" "$(labels)" "< Back|-|Sub A"
"$PANEL" ctl menu-pick 0 >/dev/null; sleep 0.5
chk "Back returns to the top" "$(labels | cut -d'|' -f1)" "Open Window"
chk "a disabled entry cannot be picked" "$("$PANEL" ctl menu-pick 4)" "error: no such menu entry"
"$PANEL" ctl menu-pick 5 >/dev/null; sleep 0.5
chk "the click reaches the application" "$(grep -c '^Event 8 clicked' "$LOG")" "1"
"$PANEL" ctl quit >/dev/null; kill $FP $XP 2>/dev/null
echo "$pass passed, $fail failed"; [ $fail = 0 ]
