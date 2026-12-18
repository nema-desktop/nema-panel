#!/bin/bash
# Needs: Xvfb, xdotool-free; build helper first: gcc -o tests/xt tests/xt.c -lX11 -lXtst ; run from the repo root: PANEL=./nema-panel XT=./tests/xt tests/kbd-test.sh
S=${S:-/tmp/nema-kbd-test}
export HOME=$S/home DISPLAY=:97 XDG_RUNTIME_DIR=$S/run LC_ALL=C.UTF-8
pkill Xvfb 2>/dev/null; pkill nema-panel 2>/dev/null; sleep 0.5
rm -rf $HOME $XDG_RUNTIME_DIR $S/out; mkdir -p $HOME/.config/nema $XDG_RUNTIME_DIR $S/out; chmod 700 $XDG_RUNTIME_DIR
Xvfb :97 -screen 0 1280x720x24 >$S/out/xvfb.log 2>&1 & sleep 3
cat > $HOME/.config/nema/panel.conf <<EOC
position = bottom
height = 40
kbd_shortcut = super+space
EOC
P=${PANEL:-./nema-panel}
$P --no-supervisor -v >$S/out/panel.out 2>&1 &
sleep 2
setxkbmap -layout us,ara -option "" -option grp:alt_shift_toggle; sleep 1.5
ctl(){ $P ctl "$@"; }
pass=0; fail=0
chk(){ if eval "$2"; then echo "PASS  $1"; pass=$((pass+1)); else echo "FAIL  $1   [$2]"; fail=$((fail+1)); fi; }
chk "panel running" "pgrep -f 'nema-panel --no-supervisor' >/dev/null"
ctl status
echo "--- search"
ctl kbd-search arab
ctl kbd-search japan
ctl kbd-search "عرب"
ctl kbd-search "فرنس"
ctl kbd-search ""
chk "all languages loaded (>80 base + variants)" "[ \$(ctl kbd-search '' | sed 's/.*total=\\([0-9]*\\).*/\\1/') -gt 500 ]"
echo "--- add/remove"
ctl kbd-add fr; sleep 1
chk "fr added" "ctl status | grep -q 'layouts=us,ara,fr'"
ctl kbd-add "ara(azerty)"; sleep 1
chk "variant added" "ctl status | grep -q 'layouts=us,ara,fr,ara' && ctl status | grep -q 'variants=,,,azerty'"
chk "kbd_layouts saved" "grep -q 'kbd_layouts = us,ara,fr,ara(azerty)' $HOME/.config/nema/panel.conf"
chk "4 groups" "ctl status | grep -q 'kbd_groups=4'"
ctl kbd-add de; sleep 0.5
chk "5th layout refused (XKB max 4)" "! ctl status | grep -q 'layouts=us,ara,fr,ara,de'"
ctl kbd-remove 2; sleep 1
chk "fr removed" "ctl status | grep -q 'layouts=us,ara,ara'"
ctl kbd-add jp; sleep 1; ctl status | grep -o 'layouts=[^ ]*'
ctl kbd-layouts us,ara; sleep 1
echo "--- options"
ctl kbd-option switch grp:ctrl_shift_toggle; sleep 1
chk "switch changed" "ctl status | grep -q 'options=.*grp:ctrl_shift_toggle' && ! ctl status | grep -q 'grp:alt_shift_toggle'"
ctl kbd-option caps ctrl:nocaps; sleep 1
chk "caps -> ctrl" "ctl status | grep -q 'ctrl:nocaps'"
chk "switch kept after caps" "ctl status | grep -q 'grp:ctrl_shift_toggle'"
ctl kbd-option caps caps:escape; sleep 1
chk "caps replaced (no ctrl:nocaps)" "! ctl status | grep -q 'ctrl:nocaps' && ctl status | grep -q 'caps:escape'"
ctl kbd-option caps default; sleep 1
chk "caps default" "! ctl status | grep -q 'caps:'"
ctl kbd-repeat 250 40; sleep 0.5
chk "repeat applied" "xset q | grep -q 'auto repeat delay:  250    repeat rate:  40'"
echo "--- survive setxkbmap reset + reload"
setxkbmap -layout us -option ""; sleep 1; ctl reload; sleep 2
chk "layouts re-applied from panel.conf" "ctl status | grep -q 'layouts=us,ara'"
chk "switch re-applied" "ctl status | grep -q 'grp:ctrl_shift_toggle'"
chk "repeat re-applied" "xset q | grep -q 'auto repeat delay:  250    repeat rate:  40'"
echo "--- Super+Space"
ctl kbd-set 0; sleep 0.3
${XT:-./tests/xt} Super_L+space; sleep 0.6
chk "Super+Space switches layout" "ctl status | grep -q 'kbd_index=1'"
${XT:-./tests/xt} Super_L+space; sleep 0.6
chk "Super+Space switches back" "ctl status | grep -q 'kbd_index=0'"
echo "pass=$pass fail=$fail"
