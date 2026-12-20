"""Small helpers around Gio D-Bus proxies."""

from gi.repository import Gio, GLib


def proxy(bus_type, name, path, iface, flags=Gio.DBusProxyFlags.NONE):
    try:
        return Gio.DBusProxy.new_for_bus_sync(bus_type, flags, None, name, path, iface, None)
    except GLib.Error as e:
        print(f"intide: dbus {name} {iface}: {e.message}")
        return None


def prop(p, name, default=None):
    if p is None:
        return default
    v = p.get_cached_property(name)
    return v.unpack() if v is not None else default


def set_prop(bus, name, path, iface, prop_name, variant, callback=None):
    bus.call(name, path, "org.freedesktop.DBus.Properties", "Set",
             GLib.Variant("(ssv)", (iface, prop_name, variant)), None,
             Gio.DBusCallFlags.NONE, -1, None,
             (lambda b, r: _finish(b, r, callback)), None)


def _finish(bus, res, callback):
    try:
        out = bus.call_finish(res)
        if callback:
            callback(out, None)
    except GLib.Error as e:
        print(f"intide: dbus call failed: {e.message}")
        if callback:
            callback(None, e)


def call(bus_type, name, path, iface, method, args=None, callback=None, timeout=-1):
    bus = Gio.bus_get_sync(bus_type, None)
    bus.call(name, path, iface, method, args, None, Gio.DBusCallFlags.NONE, timeout, None,
             (lambda b, r: _finish(b, r, callback)), None)


def system():
    return Gio.bus_get_sync(Gio.BusType.SYSTEM, None)


def session():
    return Gio.bus_get_sync(Gio.BusType.SESSION, None)
