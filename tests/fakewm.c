/* Test helper: acts like a tiny EWMH window manager + an XEmbed tray client. */
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static Display *d; static Window root;
static Atom A(const char *n) { return XInternAtom(d, n, False); }

static Window mk(const char *title, const char *cls, unsigned long desk, unsigned long col)
{
    Window w = XCreateSimpleWindow(d, root, 100, 100, 300, 200, 0, 0, col);
    XStoreName(d, w, title);
    XClassHint ch = { (char *)cls, (char *)cls };
    XSetClassHint(d, w, &ch);
    XChangeProperty(d, w, A("_NET_WM_DESKTOP"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&desk, 1);
    unsigned long pid = getpid();
    XChangeProperty(d, w, A("_NET_WM_PID"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&pid, 1);
    /* 16x16 icon */
    unsigned long ic[2 + 256];
    ic[0] = 16; ic[1] = 16;
    for (int i = 0; i < 256; i++) ic[2 + i] = 0xFF000000UL | col;
    XChangeProperty(d, w, A("_NET_WM_ICON"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)ic, 258);
    XMapWindow(d, w);
    return w;
}

int main(int argc, char **argv)
{
    d = XOpenDisplay(NULL); root = DefaultRootWindow(d);
    unsigned long nd = 4, cur = 0;
    XChangeProperty(d, root, A("_NET_NUMBER_OF_DESKTOPS"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&nd, 1);
    XChangeProperty(d, root, A("_NET_CURRENT_DESKTOP"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&cur, 1);
    Window w1 = mk("Terminal — bash", "XTerm", 0, 0x3060c0);
    Window w2 = mk("Document.txt - Editor", "Editor", 0, 0xc06030);
    Window w3 = mk("A window on workspace 2 that should be hidden", "Other", 1, 0x30c060);
    Window list[3] = { w1, w2, w3 };
    XChangeProperty(d, root, A("_NET_CLIENT_LIST"), XA_WINDOW, 32, PropModeReplace, (unsigned char *)list, 3);
    XChangeProperty(d, root, A("_NET_ACTIVE_WINDOW"), XA_WINDOW, 32, PropModeReplace, (unsigned char *)&w2, 1);
    XSelectInput(d, root, SubstructureRedirectMask | SubstructureNotifyMask);
    XSync(d, False);

    if (argc > 1 && !strcmp(argv[1], "tray")) {
        sleep(2);
        Atom sel = A("_NET_SYSTEM_TRAY_S0");
        Window owner = XGetSelectionOwner(d, sel);
        printf("tray owner: 0x%lx\n", owner);
        Window t = XCreateSimpleWindow(d, root, 0, 0, 24, 24, 0, 0, 0xff00ff);
        XClassHint ch = { "trayapp", "TrayApp" };
        XSetClassHint(d, t, &ch);
        unsigned long info[2] = { 0, 1 };
        XChangeProperty(d, t, A("_XEMBED_INFO"), A("_XEMBED_INFO"), 32, PropModeReplace, (unsigned char *)info, 2);
        XEvent ev; memset(&ev, 0, sizeof ev);
        ev.xclient.type = ClientMessage; ev.xclient.window = owner;
        ev.xclient.message_type = A("_NET_SYSTEM_TRAY_OPCODE"); ev.xclient.format = 32;
        ev.xclient.data.l[0] = CurrentTime; ev.xclient.data.l[1] = 0; ev.xclient.data.l[2] = t;
        XSendEvent(d, owner, False, NoEventMask, &ev);
        XSync(d, False);
    }
    for (;;) {
        XEvent ev; XNextEvent(d, &ev);
        if (ev.type == MapRequest) XMapWindow(d, ev.xmaprequest.window);
        if (ev.type == ConfigureRequest) {
            XWindowChanges c = { ev.xconfigurerequest.x, ev.xconfigurerequest.y, ev.xconfigurerequest.width,
                ev.xconfigurerequest.height, ev.xconfigurerequest.border_width, ev.xconfigurerequest.above, ev.xconfigurerequest.detail };
            XConfigureWindow(d, ev.xconfigurerequest.window, ev.xconfigurerequest.value_mask, &c);
        }
        if (ev.type == ClientMessage) {
            char *n = XGetAtomName(d, ev.xclient.message_type);
            printf("WM got %s l0=%ld l1=%ld\n", n, ev.xclient.data.l[0], ev.xclient.data.l[1]); fflush(stdout);
            if (!strcmp(n, "_NET_CURRENT_DESKTOP")) {
                unsigned long c = ev.xclient.data.l[0];
                XChangeProperty(d, root, A("_NET_CURRENT_DESKTOP"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&c, 1);
            }
            if (!strcmp(n, "_NET_ACTIVE_WINDOW")) {
                Window w = ev.xclient.window;
                XChangeProperty(d, root, A("_NET_ACTIVE_WINDOW"), XA_WINDOW, 32, PropModeReplace, (unsigned char *)&w, 1);
            }
            XFree(n);
        }
    }
}
