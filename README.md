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
