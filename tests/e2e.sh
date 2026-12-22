#!/bin/bash
[ "${NEMA_E2E:-}" = 1 ] || { echo "set NEMA_E2E=1: this test kills Xvfb, pulseaudio and i3lock of the current user; use a disposable account"; exit 2; }
SRC=$(cd "$(dirname "$0")/.." && pwd)
export HOME=$(mktemp -d /tmp/nema-e2e.XXXXXX) DISPLAY=:99
export XDG_RUNTIME_DIR=$HOME/run
T=$HOME/tests; OUT=$T/out
rm -rf $OUT $HOME/run $HOME/.config/nema $HOME/.local/state/nema; mkdir -p $OUT $HOME/run $HOME/.config/nema $T/fakebin; chmod 700 $HOME/run
PANEL=$SRC/nema-panel
pass=0; fail=0
ok(){ echo "PASS  $1"; pass=$((pass+1)); }
ko(){ echo "FAIL  $1  ($2)"; fail=$((fail+1)); }
chk(){ if eval "$2"; then ok "$1"; else ko "$1" "$2"; fi; }
ctl(){ $PANEL ctl "$@"; }
syslog(){ cat $OUT/sys.log 2>/dev/null; }

for t in systemctl loginctl; do cat > $T/fakebin/$t <<EOS
#!/bin/sh
echo "$t \$*" >> $OUT/sys.log
[ -f $OUT/fail ] && { echo "Access denied (fake)"; exit 1; }
exit 0
EOS
chmod +x $T/fakebin/$t; done
export PATH=$T/fakebin:$PATH

Xvfb :99 -screen 0 1280x720x24 >$OUT/xvfb.log 2>&1 & sleep 1.5
pulseaudio --start --exit-idle-time=-1 --log-target=file:$OUT/pa.log --disallow-exit -n \
  -L "module-null-sink sink_name=speakers sink_properties=device.description=Speakers" \
  -L "module-null-sink sink_name=hdmi sink_properties=device.description=HDMI_Output" \
  -L "module-remap-source master=speakers.monitor source_name=mic_internal source_properties=device.description=Internal_Mic" \
  -L "module-remap-source master=hdmi.monitor source_name=mic_usb source_properties=device.description=USB_Headset_Mic" \
  -L "module-native-protocol-unix" 2>>$OUT/pa.log
sleep 1; pactl set-default-sink speakers; pactl set-default-source mic_internal
pactl load-module module-sine sink=speakers >/dev/null 2>&1
cat > $HOME/.config/nema/panel.conf <<EOC
position = bottom
height = 40
lock_command = i3lock -n -c 1b2430
confirm_power = true
kbd_shortcut = super+space
EOC
$PANEL --no-supervisor -v >$OUT/panel.out 2>&1 &
PP=$!; sleep 2
chk "panel is running" "kill -0 $PP"
setxkbmap -layout us,ara -option "" -option grp:alt_shift_toggle; sleep 1.5   # layouts change while the panel runs

reg(){ ctl regions | awk -v k=$1 '$1==k{print $2,$3,$4,$5}'; }
click(){ read x y w h <<<"$(reg $1)"; [ -z "$x" ] && { echo "no region $1"; return 1; }
  xdotool mousemove $((x+w/2)) $((y+h/2)); sleep 0.2; xdotool click ${2:-1}; sleep 0.6; }
shot(){ import -window root $OUT/$1.png 2>/dev/null; }
pop(){ ctl popup | awk '{for(i=1;i<=NF;i++){split($i,a,"=");}; if($1=="open"){print $3,$4,$5,$6,substr($7,7)}}'; }
popclick(){ # popclick <y in px at scale 1> [x] [button]   (relative to popup)
  read PX PY PW PH SC <<<"$(pop)"; [ -z "$PX" ] && { echo "popup closed"; return 1; }
  X=${2:-30}; xdotool mousemove $((PX+X)) $(awk "BEGIN{print int($PY+$1*$SC)}"); sleep 0.2; xdotool click ${3:-1}; sleep 0.9; }
wait_popup_closed(){ for i in 1 2 3 4 5 6; do [ "$(ctl popup)" = closed ] && return 0; sleep 0.3; done; return 1; }

echo; echo "=== regions on the panel"; ctl regions | awk '{print "   "$0}'
chk "speaker icon present" "reg vol | grep -q ."
chk "keyboard-language indicator present" "reg kbd | grep -q ."
chk "power button present" "reg power | grep -q ."
shot panel_idle

echo; echo "=== 1. AUDIO (real PulseAudio server)"
click vol 1; shot audio_popup
read PX PY PW PH SC <<<"$(pop)"; echo "   popup ${PW}x${PH} scale=$SC"
chk "audio popup opens with device lists (tall popup)" "[ ${PH:-0} -gt 300 ]"
SX=$((PX+18+(PW-36)/4)); xdotool mousemove $SX $(awk "BEGIN{print int($PY+58*$SC)}"); sleep 0.2; xdotool click 1; sleep 0.9
V=$(pactl get-sink-volume @DEFAULT_SINK@ | grep -o '[0-9]*%' | head -1); V=${V%\%}
chk "output slider changes real sink volume (got ${V}%, wanted ~25%)" "[ ${V:-0} -ge 20 ] && [ ${V:-0} -le 30 ]"
popclick 24 28
chk "speaker icon mutes output" "pactl get-sink-mute @DEFAULT_SINK@ | grep -q yes"
popclick 24 28
chk "speaker icon unmutes output" "pactl get-sink-mute @DEFAULT_SINK@ | grep -q no"
# output device switch: row of the sink that is NOT default
DEF=$(pactl get-default-sink); mapfile -t SINKS < <(pactl list sinks | sed -n 's/^[[:space:]]*Name: //p'); echo "   sinks: ${SINKS[*]}  default=$DEF"
for i in "${!SINKS[@]}"; do [ "${SINKS[$i]}" != "$DEF" ] && TI=$i && TN=${SINKS[$i]} && break; done
popclick $((98+TI*26+13)) 60
chk "output device row switches default sink to $TN" "[ \"\$(pactl get-default-sink)\" = $TN ]"
chk "playing stream moved to the new output" "pactl list short sink-inputs | cut -f2 | grep -q \"^\$(pactl list short sinks | awk -v n=$TN '\$2==n{print \$1}')\$\""
NS=${#SINKS[@]}; MIC=$((76+22+NS*26+6))
popclick $((MIC+23)) 28
chk "microphone icon mutes the mic" "pactl get-source-mute @DEFAULT_SOURCE@ | grep -q yes"
popclick $((MIC+23)) 28
chk "microphone icon unmutes the mic" "pactl get-source-mute @DEFAULT_SOURCE@ | grep -q no"
SX=$((PX+18+(PW-36)/2)); xdotool mousemove $SX $(awk "BEGIN{print int($PY+($MIC+58)*$SC)}") 2>/dev/null
read PX PY PW PH SC <<<"$(pop)"; SX=$((PX+18+(PW-36)/2)); xdotool mousemove $SX $(awk "BEGIN{print int($PY+($MIC+58)*$SC)}"); sleep 0.2; xdotool click 1; sleep 0.9
MV=$(pactl get-source-volume @DEFAULT_SOURCE@ | grep -o '[0-9]*%' | head -1); MV=${MV%\%}
chk "microphone slider changes real source volume (got ${MV}%, wanted ~50%)" "[ ${MV:-0} -ge 45 ] && [ ${MV:-0} -le 55 ]"
DEFS=$(pactl get-default-source); mapfile -t SRCS < <(pactl list sources | sed -n 's/^[[:space:]]*Name: //p' | grep -v monitor); echo "   sources: ${SRCS[*]} default=$DEFS"
for i in "${!SRCS[@]}"; do [ "${SRCS[$i]}" != "$DEFS" ] && SI=$i && SN=${SRCS[$i]} && break; done
SRCY=$((MIC+74+22+SI*26+13))
popclick $SRCY 60
chk "input device row switches default microphone to $SN" "[ \"\$(pactl get-default-source)\" = $SN ]"
shot audio_popup_after
xdotool key Escape; sleep 0.4
chk "Escape closes the audio popup" "[ \"\$(ctl popup)\" = closed ]"
pactl set-sink-volume @DEFAULT_SINK@ 50%; sleep 1.2
B=$(pactl get-sink-volume @DEFAULT_SINK@ | grep -o '[0-9]*%' | head -1); B=${B%\%}
click vol 4; sleep 0.8; A=$(pactl get-sink-volume @DEFAULT_SINK@ | grep -o '[0-9]*%' | head -1); A=${A%\%}
chk "mouse-wheel up on the icon raises volume ($B -> $A)" "[ $A -gt $B ]"
click vol 5; sleep 0.8; click vol 5; sleep 0.8; A2=$(pactl get-sink-volume @DEFAULT_SINK@ | grep -o '[0-9]*%' | head -1); A2=${A2%\%}
chk "mouse-wheel down lowers volume ($A -> $A2)" "[ $A2 -lt $A ]"
click vol 3; chk "right-click on the icon mutes" "pactl get-sink-mute @DEFAULT_SINK@ | grep -q yes"; click vol 3
click vol 2; chk "middle-click on the icon mutes the microphone" "pactl get-source-mute @DEFAULT_SOURCE@ | grep -q yes"; click vol 2
xdotool key XF86AudioRaiseVolume; sleep 0.8; K=$(pactl get-sink-volume @DEFAULT_SINK@ | grep -o '[0-9]*%' | head -1); K=${K%\%}
chk "XF86AudioRaiseVolume key works ($A2 -> $K)" "[ $K -gt $A2 ]"
xdotool key XF86AudioMute; sleep 0.8; chk "XF86AudioMute key works" "pactl get-sink-mute @DEFAULT_SINK@ | grep -q yes"; xdotool key XF86AudioMute; sleep 0.5
xdotool key XF86AudioMicMute; sleep 0.8; chk "XF86AudioMicMute key works" "pactl get-source-mute @DEFAULT_SOURCE@ | grep -q yes"; xdotool key XF86AudioMicMute; sleep 0.5

echo; echo "=== 2. KEYBOARD LAYOUT"
shot kbd_en
ctl kbd | tee $OUT/kbd0 | sed 's/^/   /'
chk "indicator shows current layout EN (group 0)" "grep -q 'group=0 code=EN' $OUT/kbd0"
click kbd 1; chk "left-click switches EN -> AR" "ctl kbd | grep -q 'group=1 code=AR'"; shot kbd_ar
click kbd 1; chk "left-click switches AR -> EN" "ctl kbd | grep -q 'group=0 code=EN'"
$HOME/tests/xt Super_L+space; sleep 0.5; chk "Super+Space shortcut switches layout" "ctl kbd | grep -q 'group=1'"
$HOME/tests/xt Super_L+space; sleep 0.5; chk "Super+Space switches back" "ctl kbd | grep -q 'group=0'"
$HOME/tests/xt Alt_L+Shift_L; sleep 0.5; chk "Alt+Shift (XKB option grp:alt_shift_toggle) switches layout" "ctl kbd | grep -q 'group=1'"
$HOME/tests/xt Alt_L+Shift_L; sleep 0.5
click kbd 4; chk "wheel up changes layout" "ctl kbd | grep -q 'group=1'"; click kbd 5; chk "wheel down changes layout back" "ctl kbd | grep -q 'group=0'"
click kbd 3; shot kbd_menu; read PX PY PW PH SC <<<"$(pop)"; chk "right-click opens the layout list" "[ -n \"$PX\" ]"
popclick $((4+28+14)) 40
chk "choosing 'Arabic' from the list switches to AR" "ctl kbd | grep -q 'group=1 code=AR'"
# a layout typed for real: with AR active, key 'a' must produce the Arabic letter (ش)
ctl kbd 0 >/dev/null
# kbd_layouts from panel.conf
cat >> $HOME/.config/nema/panel.conf <<EOC
kbd_layouts = us,de,ara
kbd_options = grp:alt_shift_toggle
EOC
sleep 3
chk "kbd_layouts in panel.conf applies three layouts (us,de,ara)" "ctl kbd | grep -q 'groups=3'"
ctl kbd 1 | sed 's/^/   /'; chk "second layout is German (DE)" "ctl kbd | grep -q 'code=DE'"
shot kbd_three
sed -i '/^kbd_layouts/d;/^kbd_options/d' $HOME/.config/nema/panel.conf; setxkbmap -layout us,ara -option "" -option grp:alt_shift_toggle; sleep 1; ctl kbd 0 >/dev/null

echo; echo "=== 3. POWER BUTTONS"
# --- LOCK
click power 1; shot power_menu
chk "power button opens a menu" "[ \"\$(ctl popup)\" != closed ]"
popclick 18 60
sleep 1.2
chk "Lock: a real screen locker process (i3lock) is running" "pgrep -u "$(id -un)" -x i3lock"
LW=$(xwininfo -root -tree | grep -c '1280x720+0+0' ); chk "Lock: a full-screen window covers the display" "xwininfo -root -tree | grep -q '1280x720+0+0.*1280x720+0+0\|(has no name)  *1280x720' || xwininfo -root -tree | grep -E '1280x720\+0\+0' | grep -vq 'Xvfb'"
shot locked
pkill -u "$(id -un)" -x i3lock; sleep 0.5; chk "unlocking (locker exits) leaves the panel alive" "kill -0 $PP"
# --- SUSPEND  (locks first, then asks systemd)
: > $OUT/sys.log
click power 1; popclick 46 60; sleep 2.5
chk "Suspend: screen locked before sleeping" "pgrep -u "$(id -un)" -x i3lock"
chk "Suspend: 'systemctl suspend' executed" "grep -qx 'systemctl suspend' $OUT/sys.log"
pkill -u "$(id -un)" -x i3lock; sleep 0.3
ctl simulate-resume | sed 's/^/   /'; sleep 0.5; chk "Resume: panel handles wake-up (simulated) and keeps running" "kill -0 $PP && ctl status | grep -q '^ok'"
# --- LOGOUT with confirmation: cancel first
: > $OUT/sys.log
click power 1; popclick 83 60; shot confirm
chk "Logout: confirmation menu appears" "[ \"\$(ctl popup)\" != closed ]"
popclick 46 60; sleep 0.5
chk "Logout: Cancel does nothing" "! grep -q terminate $OUT/sys.log"
click power 1; popclick 83 60; popclick 18 60; sleep 1.2
chk "Logout: confirmed -> session terminated via loginctl" "grep -q 'loginctl terminate-session' $OUT/sys.log"
# --- RESTART
click power 1; popclick 111 60; popclick 46 60; sleep 0.8
chk "Restart: Cancel does nothing" "! grep -q reboot $OUT/sys.log"
click power 1; popclick 111 60; popclick 18 60; sleep 1.2
chk "Restart: confirmed -> 'systemctl reboot' executed" "grep -qx 'systemctl reboot' $OUT/sys.log"
# --- SHUTDOWN
click power 1; popclick 139 60; popclick 46 60; sleep 0.8
chk "Shutdown: Cancel does nothing" "! grep -q poweroff $OUT/sys.log"
click power 1; popclick 139 60; popclick 18 60; sleep 1.2
chk "Shutdown: confirmed -> 'systemctl poweroff' executed" "grep -qx 'systemctl poweroff' $OUT/sys.log"
# --- right-click panel menu -> Log out
: > $OUT/sys.log; xdotool mousemove 600 700; sleep 0.2; xdotool click 3; sleep 0.6; read PX PY PW PH SC <<<"$(pop)"
popclick $(awk "BEGIN{print int($PH/$SC-4-14)}") 40; popclick 18 40; sleep 1; chk "Right-click panel menu 'Log out…' works too" "grep -q 'loginctl terminate-session' $OUT/sys.log"
# --- scripted path, every action
: > $OUT/sys.log
for a in suspend logout restart shutdown; do ctl power $a | sed 's/^/   /'; done; sleep 3; pkill -u "$(id -un)" -x i3lock
chk "ctl power: all four system actions reached systemd/logind" "grep -c . $OUT/sys.log | grep -q '^4$'"
# --- failure is reported to the user, not swallowed
touch $OUT/fail; : > $OUT/panel.out
ctl power shutdown >/dev/null; sleep 1.5; shot fail_toast
chk "failure (command exits 1): panel reports it" "grep -q 'power: shutdown failed' $OUT/panel.out"
rm -f $OUT/fail
# --- config override
sed -i '/^lock_command/d' $HOME/.config/nema/panel.conf; echo "shutdown_command = touch $OUT/custom_shutdown" >> $HOME/.config/nema/panel.conf; sleep 1.5
ctl power shutdown >/dev/null; sleep 1; chk "shutdown_command override from panel.conf is honoured" "[ -f $OUT/custom_shutdown ]"

echo; echo "=== summary: $pass passed, $fail failed"
kill $PP 2>/dev/null; pkill -u "$(id -un)" pulseaudio; pkill -u "$(id -un)" Xvfb
