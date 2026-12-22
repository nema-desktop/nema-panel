import sys, os
import gi
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib
LOG = sys.argv[1]
def log(s):
    open(LOG, "a").write(s + "\n")

ITEM_XML = """<node><interface name="org.kde.StatusNotifierItem">
<property name="Id" type="s" access="read"/><property name="Title" type="s" access="read"/>
<property name="Status" type="s" access="read"/><property name="IconName" type="s" access="read"/>
<property name="Menu" type="o" access="read"/><property name="ItemIsMenu" type="b" access="read"/>
<method name="ContextMenu"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
<method name="Activate"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
<method name="SecondaryActivate"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
</interface></node>"""
MENU_XML = """<node><interface name="com.canonical.dbusmenu">
<method name="GetLayout"><arg type="i" direction="in"/><arg type="i" direction="in"/><arg type="as" direction="in"/><arg type="u" direction="out"/><arg type="(ia{sv}av)" direction="out"/></method>
<method name="AboutToShow"><arg type="i" direction="in"/><arg type="b" direction="out"/></method>
<method name="Event"><arg type="i" direction="in"/><arg type="s" direction="in"/><arg type="v" direction="in"/><arg type="u" direction="in"/></method>
</interface></node>"""

def V(t, v): return GLib.Variant(t, v)
def node(i, props, kids=()):
    return GLib.Variant("(ia{sv}av)", (i, props, [GLib.Variant("v", k) if False else k for k in kids]))

def item(i, **p):
    d = {}
    for k, (t, v) in p.items():
        d[k.replace("_", "-")] = V(t, v)
    return (i, d, [])

def layout():
    sub = (4, {"label": V("s", "_More")}, [V("(ia{sv}av)", item(5, label=("s", "Sub A")))])
    kids = [
        item(1, label=("s", "_Open Window")),
        item(2, type=("s", "separator")),
        item(3, label=("s", "Mute"), toggle_type=("s", "checkmark"), toggle_state=("i", 1)),
        sub,
        item(6, label=("s", "Hidden thing"), visible=("b", False)),
        item(7, label=("s", "Quit later"), enabled=("b", False)),
        item(8, label=("s", "Quit")),
    ]
    root = (0, {"children-display": V("s", "submenu")}, [V("(ia{sv}av)", k) for k in kids])
    return V("(ia{sv}av)", root)

def item_call(conn, sender, path, iface, method, params, inv):
    log("ITEM " + method)
    inv.return_value(None)
def item_prop(conn, sender, path, iface, name):
    return {"Id": V("s", "fake"), "Title": V("s", "Fake App"), "Status": V("s", "Active"),
            "IconName": V("s", "applications-system"), "Menu": V("o", "/MenuBar"), "ItemIsMenu": V("b", False)}[name]
def menu_call(conn, sender, path, iface, method, params, inv):
    if method == "GetLayout":
        log("GetLayout")
        inv.return_value(GLib.Variant.new_tuple(V("u", 1), layout()))
    elif method == "AboutToShow":
        log("AboutToShow"); inv.return_value(V("(b)", (False,)))
    elif method == "Event":
        i, kind, data, ts = params.unpack()
        log("Event %d %s" % (i, kind)); inv.return_value(None)

def on_bus(conn, name):
    conn.register_object("/StatusNotifierItem", Gio.DBusNodeInfo.new_for_xml(ITEM_XML).interfaces[0], item_call, item_prop, None)
    conn.register_object("/MenuBar", Gio.DBusNodeInfo.new_for_xml(MENU_XML).interfaces[0], menu_call, None, None)
    log("objects")
def on_name(conn, name):
    conn.call_sync("org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher",
                   "RegisterStatusNotifierItem", V("(s)", (name,)), None, Gio.DBusCallFlags.NONE, 3000, None)
    log("registered")
Gio.bus_own_name(Gio.BusType.SESSION, "org.kde.StatusNotifierItem-4242-1", Gio.BusNameOwnerFlags.NONE, on_bus, on_name, None)
GLib.MainLoop().run()
