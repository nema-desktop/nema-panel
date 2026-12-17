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

## الصوت / اللغة / الباور
- **الصوت** (أيقونة السماعة): نقرة = نافذة فيها مستوى الصوت، اختيار مخرج الصوت، مستوى الميكروفون وكتمه، واختيار مدخل الصوت. عجلة الماوس = مستوى الصوت، كليك يمين = كتم، كليك أوسط = كتم الميكروفون، ومفاتيح XF86Audio* تعمل. تبديل الأجهزة يحتاج `pactl` (PulseAudio أو pipewire-pulse).
- **لغة لوحة المفاتيح** (مربع EN/AR): نقرة = التبديل للتالية، كليك يمين = قائمة اللغات، العجلة = تبديل. الاختصار الافتراضي `Super+Space` (`kbd_shortcut`)، و`Alt+Shift` عبر XKB لو ضبطت `kbd_layouts` و`kbd_options`.
- **زر الباور** (⏻ أقصى اليمين): Lock / Suspend / Log out / Restart / Shut down. أوامر `ctl`: `nema-panel ctl power lock|suspend|logout|restart|shutdown`.
  - Lock يشغّل locker حقيقي (nema-lock, xsecurelock, i3lock, slock ...) — ثبّت واحداً منها (مثلاً `pacman -S i3lock`) أو حدد `lock_command`.
  - Suspend يقفل الشاشة أولاً ثم `systemctl suspend`؛ وبعد الاستيقاظ تعيد اللوحة تحميل حالتها (صوت، لغة، نوافذ، اختصارات).
  - Logout يستخدم `nema-session --logout` ثم `loginctl terminate-session`.
  - Restart/Shutdown عبر `systemctl reboot|poweroff` (يتطلب polkit للجلسة المحلية النشطة، وهو الوضع الافتراضي).
  - أي فشل يظهر كإشعار بدل أن يُبتلع.
