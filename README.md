# Nema Panel

شريط مهام خفيف لبيئة Nema Desktop (فوق IceWM) مكتوب بلغة C — Xlib + Cairo فقط (Pango اختياري).

## البناء
    sudo apt install build-essential pkg-config libx11-dev libcairo2-dev libpango1.0-dev   # pango اختياري
    make && sudo make install
`make` يكتشف Pango تلقائياً. **مع Pango** تظهر العناوين العربية متصلة الحروف؛ بدونه تظهر الحروف منفصلة.
مكتبات D-Bus وXinerama تُحمَّل وقت التشغيل (`dlopen`) فلا تلزم ملفات التطوير لها.

## التشغيل
    nema-panel                 # مع مشرف يعيد التشغيل تلقائياً لو انهار
    nema-panel --no-supervisor -v
    nema-panel ctl status | reload | toggle-start | dnd on|off | notify "عنوان | نص" | clear | workspace 2 | quit
الإعدادات: `~/.config/nema/panel.conf` (انظر `panel.conf.example`) — السجل: `~/.local/state/nema/panel.log`.

## الاختبار
`tests/fakewm.c` يحاكي مدير نوافذ EWMH وأيقونة XEmbed، و`tests/click.c` يرسل نقرات اصطناعية (يعمل على Xvfb).

## Sound devices, microphone and keyboard layout

- **Volume popup** (click the speaker): output volume, the list of **output devices**,
  the **microphone** level and mute, and the list of **input devices**. Choosing a
  device makes it the default and moves the streams that are playing. It uses
  `pactl` (PulseAudio or PipeWire with pipewire-pulse); with only `wpctl` the
  devices come from `wpctl status`. Without either, only the volume is shown.
- **Keyboard layout**: the indicator shows the current layout (EN, AR...). Left click or
  mouse wheel switch, right click opens the list of layouts. It follows any change,
  including the XKB shortcut (for example Alt+Shift) and `nema-panel ctl kbd-next`,
  `kbd-prev`, `kbd-set N`.
- `nema-panel ctl status` also prints `kbd=`, `kbd_index=`, `volume=` and `muted=`.
- `make install` also installs `/etc/xdg/autostart/nema-panel.desktop`: the panel is a component
  of the Nema session, so it starts by itself at login. It declares `X-Nema-Provides=taskbar;tray;
  notifications;volume`, which makes the session switch off IceWM's taskbar and skip the fallback
  notification daemon and volume icon.

## Power button and keyboard layouts (1.0.1)
- **Power button** (⏻, far right): Lock, Suspend, Log out, Restart, Shut down. Log out / Restart / Shut down ask for
  confirmation (`confirm_power = false` turns it off); Suspend locks the screen first (`lock_on_suspend`).
  A failing command is reported on screen. `nema-panel ctl power lock|suspend|logout|restart|shutdown` does the same from a script.
- **Layout indicator** is always visible. Click switches (or opens the menu when there is only one layout); right click
  opens the menu: switch, **Add** a language, **Remove** one. The list is saved as `kbd_layouts` in panel.conf and
  re-applied at every start. No helper package is needed.

## Every keyboard language, and keyboard settings (1.0.2)
- **All languages**: the layout list is read from the XKB rules file of the system (`/usr/share/X11/xkb/rules/evdev.lst`,
  package `xkeyboard-config`): about 100 languages and 490 variants (e.g. `ara(azerty)`, `jp(kana)`, `in(hin-wx)`), not a fixed table.
  Click the layout indicator: left click switches, **right click → "Add or remove languages…"** opens a window with a search box
  (English names, codes, and Arabic names for the common languages). Click a language to add it, click it again (or the ×) to remove it,
  ▲ moves it up. XKB itself allows at most **4 active layouts**; any language in the list can be one of them.
- **Settings tab** (right click → "Keyboard settings…"): switch shortcut (Alt+Shift, Ctrl+Shift, Win+Space, Caps Lock, ...),
  Caps Lock behaviour (Esc, Ctrl, Backspace, ...), key repeat delay and speed, and the panel's own shortcut (`kbd_shortcut`, default Super+Space).
  Left click on a row = next value, right click = previous. Everything is saved to `panel.conf` and re-applied at each start.
- `kbd_shortcut` (default `super+space`) is now really implemented; before, the setting was read but nothing used it.
- `nema-panel ctl kbd-search TEXT | kbd-add CODE[(VARIANT)] | kbd-remove N | kbd-option switch|caps VALUE | kbd-repeat DELAY RATE | kbd-ui [settings]`.
- Fixed: a long stray diagonal line from the Nema button to the power button (a Cairo path left over from the last text was connected to the power icon).
- Needs `setxkbmap` (`xorg-setxkbmap`) and `xkeyboard-config`.

## Menus of application indicators (dbusmenu, 1.0.3)

Right-click an indicator (StatusNotifier) that offers a `com.canonical.dbusmenu` menu: the panel reads the menu from the
application, draws it, and sends the chosen entry back (submenus open with a Back entry, check marks, disabled and hidden
entries are respected). Indicators without such a menu still get the plain `ContextMenu` call.
Test: `PYTHON=python3.12 dbus-run-session -- tests/dbusmenu-test.sh ./nema-panel` (needs Xvfb and python3 with gi).

Legacy (XEmbed) tray applications dock into the bar too (`xembed=true`, the default). Test: `dbus-run-session -- tests/xembed-test.sh ./nema-panel` (needs Xvfb, xdotool, a C compiler).
