/* Test helper: send a synthetic button press to the panel or to the topmost window. */
#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv)
{
    Display *d = XOpenDisplay(NULL);
    Window root = DefaultRootWindow(d), r, p, *ch; unsigned n;
    XQueryTree(d, root, &r, &p, &ch, &n);
    Window target = 0;
    int want_top = argc > 4 && !strcmp(argv[4], "top");
    for (unsigned i = 0; i < n; i++) {
        char *nm = NULL;
        if (!want_top && XFetchName(d, ch[i], &nm) && nm && !strcmp(nm, "Nema Panel")) target = ch[i];
        if (nm) XFree(nm);
        XWindowAttributes a;
        if (want_top && XGetWindowAttributes(d, ch[i], &a) && a.map_state == IsViewable && a.override_redirect) target = ch[i];
    }
    if (!target) { fprintf(stderr, "target not found\n"); return 1; }
    XWindowAttributes a; XGetWindowAttributes(d, target, &a);
    XEvent ev; memset(&ev, 0, sizeof ev);
    ev.xbutton.type = ButtonPress; ev.xbutton.window = target; ev.xbutton.root = root;
    ev.xbutton.x = atoi(argv[1]); ev.xbutton.y = atoi(argv[2]); ev.xbutton.button = atoi(argv[3]);
    ev.xbutton.x_root = a.x + ev.xbutton.x; ev.xbutton.y_root = a.y + ev.xbutton.y; ev.xbutton.same_screen = True;
    XSendEvent(d, target, True, ButtonPressMask, &ev);
    XSync(d, False);
    return 0;
}
