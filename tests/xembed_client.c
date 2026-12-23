/* Test helper: a legacy XEmbed tray application.
 *   xembed_client [seconds]
 * Docks itself into the system tray, then prints one line per event on stdout:
 *   docked parent=<window> w=<w> h=<h>   (after XEMBED_EMBEDDED_NOTIFY)
 *   click button=<n>                      (a ButtonPress on its window)
 *   gone                                  (the panel took it away: destroyed or reparented to the root)
 * Exits after `seconds` (default 6). */
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 6;
    Display *d = XOpenDisplay(NULL);
    if (!d) return 2;
    int scr = DefaultScreen(d);
    Window root = RootWindow(d, scr);
    char name[40];
    snprintf(name, sizeof name, "_NET_SYSTEM_TRAY_S%d", scr);
    Window owner = XGetSelectionOwner(d, XInternAtom(d, name, False));
    if (!owner) { puts("no-tray"); return 1; }

    Window w = XCreateSimpleWindow(d, root, 0, 0, 48, 48, 0, 0, 0xff8800);
    XClassHint ch = { (char *)"xembed-test", (char *)"XembedTest" };
    XSetClassHint(d, w, &ch);
    Atom info = XInternAtom(d, "_XEMBED_INFO", False);
    long inf[2] = { 0, 1 };                       /* version 0, XEMBED_MAPPED */
    XChangeProperty(d, w, info, info, 32, PropModeReplace, (unsigned char *)inf, 2);
    XSelectInput(d, w, StructureNotifyMask | ButtonPressMask);

    XEvent ev; memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.window = owner;
    ev.xclient.message_type = XInternAtom(d, "_NET_SYSTEM_TRAY_OPCODE", False);
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = CurrentTime;
    ev.xclient.data.l[1] = 0;                     /* SYSTEM_TRAY_REQUEST_DOCK */
    ev.xclient.data.l[2] = (long)w;
    XSendEvent(d, owner, False, NoEventMask, &ev);
    XFlush(d);

    Atom xembed = XInternAtom(d, "_XEMBED", False);
    time_t end = time(NULL) + secs;
    setvbuf(stdout, NULL, _IOLBF, 0);
    while (time(NULL) < end) {
        while (XPending(d)) {
            XNextEvent(d, &ev);
            if (ev.type == ClientMessage && ev.xclient.message_type == xembed && ev.xclient.data.l[1] == 0) {
                Window r, par, *kids; unsigned nk;
                XWindowAttributes a;
                XSync(d, False);
                XQueryTree(d, w, &r, &par, &kids, &nk);
                if (kids) XFree(kids);
                XGetWindowAttributes(d, w, &a);
                printf("docked parent=%lu w=%d h=%d\n", par, a.width, a.height);
            } else if (ev.type == ButtonPress) {
                printf("click button=%u\n", ev.xbutton.button);
            } else if (ev.type == ReparentNotify && ev.xreparent.parent == root) {
                puts("gone");
            }
        }
        usleep(50000);
    }
    return 0;
}
