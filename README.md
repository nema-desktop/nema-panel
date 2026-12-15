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
