//! Small helpers around GIO D-Bus proxies.

use gio::prelude::*;
use glib::Variant;

pub fn proxy(bus: gio::BusType, name: &str, path: &str, iface: &str) -> Option<gio::DBusProxy> {
    proxy_with_flags(bus, gio::DBusProxyFlags::NONE, name, path, iface)
}

pub fn proxy_with_flags(bus: gio::BusType, flags: gio::DBusProxyFlags, name: &str, path: &str, iface: &str) -> Option<gio::DBusProxy> {
    match gio::DBusProxy::for_bus_sync(bus, flags, None, name, path, iface, gio::Cancellable::NONE) {
        Ok(p) => Some(p),
        Err(e) => {
            eprintln!("intide: dbus {name} {iface}: {}", e.message());
            None
        }
    }
}

/// A cached property converted to `T`.
pub fn prop<T: glib::variant::FromVariant>(p: Option<&gio::DBusProxy>, name: &str) -> Option<T> {
    p?.cached_property(name)?.get::<T>()
}

/// A cached property unwrapped from any `v` boxing.
pub fn prop_variant(p: Option<&gio::DBusProxy>, name: &str) -> Option<Variant> {
    let v = p?.cached_property(name)?;
    Some(v.as_variant().unwrap_or(v))
}

pub fn system() -> Option<gio::DBusConnection> {
    gio::bus_get_sync(gio::BusType::System, gio::Cancellable::NONE).ok()
}

pub fn session() -> Option<gio::DBusConnection> {
    gio::bus_get_sync(gio::BusType::Session, gio::Cancellable::NONE).ok()
}

/// Asynchronous method call; logs failures and passes the result to `callback`.
pub fn call<F>(bus: &gio::DBusConnection, name: &str, path: &str, iface: &str, method: &str, args: Option<Variant>, callback: F)
where
    F: FnOnce(Result<Variant, glib::Error>) + 'static,
{
    call_flags(bus, name, path, iface, method, args, gio::DBusCallFlags::NONE, callback)
}

#[allow(clippy::too_many_arguments)]
pub fn call_flags<F>(
    bus: &gio::DBusConnection,
    name: &str,
    path: &str,
    iface: &str,
    method: &str,
    args: Option<Variant>,
    flags: gio::DBusCallFlags,
    callback: F,
) where
    F: FnOnce(Result<Variant, glib::Error>) + 'static,
{
    let method_name = method.to_owned();
    bus.call(Some(name), path, iface, method, args.as_ref(), None, flags, -1, gio::Cancellable::NONE, move |r| {
        if let Err(e) = &r {
            eprintln!("intide: dbus call {method_name} failed: {}", e.message());
        }
        callback(r);
    });
}

/// Fire-and-forget call.
pub fn call_simple(bus: &gio::DBusConnection, name: &str, path: &str, iface: &str, method: &str, args: Option<Variant>) {
    call(bus, name, path, iface, method, args, |_| {});
}

/// `org.freedesktop.DBus.Properties.Set`.
pub fn set_prop(bus: &gio::DBusConnection, name: &str, path: &str, iface: &str, prop: &str, value: Variant) {
    call_simple(bus, name, path, "org.freedesktop.DBus.Properties", "Set", Some((iface, prop, value).to_variant()));
}
