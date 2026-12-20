//! Media players over MPRIS, for the quick settings media card.

use std::cell::RefCell;
use std::rc::Rc;

use gio::prelude::*;
use intide_common::signal::Signal;

const PREFIX: &str = "org.mpris.MediaPlayer2.";
const PATH: &str = "/org/mpris/MediaPlayer2";
const PLAYER: &str = "org.mpris.MediaPlayer2.Player";

pub struct Player {
    pub bus_name: String,
    proxy: gio::DBusProxy,
}

impl Player {
    fn prop<T: glib::variant::FromVariant>(&self, name: &str) -> Option<T> {
        self.proxy.cached_property(name)?.get()
    }

    pub fn playing(&self) -> bool {
        self.prop::<String>("PlaybackStatus").as_deref() == Some("Playing")
    }

    fn metadata(&self) -> glib::VariantDict {
        glib::VariantDict::new(self.proxy.cached_property("Metadata").as_ref())
    }

    /// Short player name as playerctl reports it (`firefox` for `org.mpris.MediaPlayer2.firefox.instance1`).
    pub fn name(&self) -> String {
        let rest = self.bus_name.strip_prefix(PREFIX).unwrap_or(&self.bus_name);
        rest.split('.').next().unwrap_or(rest).to_owned()
    }

    fn method(&self, name: &str) {
        self.proxy.call(name, None, gio::DBusCallFlags::NONE, -1, gio::Cancellable::NONE, |_| {});
    }
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct MediaInfo {
    pub title: String,
    pub artist: String,
    pub art: String,
    pub playing: bool,
    pub app: String,
    pub can_next: bool,
    pub can_prev: bool,
}

pub struct Media {
    players: RefCell<Vec<Rc<Player>>>,
    _watch: RefCell<Option<gio::SignalSubscription>>,
    pub changed: Signal,
}

crate::singleton!(Media);

impl Media {
    fn new() -> Rc<Media> {
        let media = Rc::new(Media { players: RefCell::new(Vec::new()), _watch: RefCell::new(None), changed: Signal::new() });
        let Some(bus) = crate::dbus::session() else { return media };
        // Players come and go: follow NameOwnerChanged for the MPRIS prefix.
        let weak = Rc::downgrade(&media);
        let sub = bus.subscribe_to_signal(
            Some("org.freedesktop.DBus"),
            Some("org.freedesktop.DBus"),
            Some("NameOwnerChanged"),
            Some("/org/freedesktop/DBus"),
            None,
            gio::DBusSignalFlags::NONE,
            move |signal| {
                let Some(media) = weak.upgrade() else { return };
                let Some((name, _old, new)) = signal.parameters.get::<(String, String, String)>() else { return };
                if !name.starts_with(PREFIX) {
                    return;
                }
                if new.is_empty() {
                    media.players.borrow_mut().retain(|p| p.bus_name != name);
                    media.changed.notify();
                } else {
                    media.add(&name);
                }
            },
        );
        *media._watch.borrow_mut() = Some(sub);
        let names = bus
            .call_sync(Some("org.freedesktop.DBus"), "/org/freedesktop/DBus", "org.freedesktop.DBus", "ListNames",
                None, None, gio::DBusCallFlags::NONE, 1000, gio::Cancellable::NONE)
            .ok()
            .and_then(|v| v.get::<(Vec<String>,)>())
            .map(|(n,)| n)
            .unwrap_or_default();
        for name in names.iter().filter(|n| n.starts_with(PREFIX)) {
            media.add(name);
        }
        media
    }

    fn add(self: &Rc<Self>, name: &str) {
        if self.players.borrow().iter().any(|p| p.bus_name == name) {
            return;
        }
        let weak = Rc::downgrade(self);
        let name_owned = name.to_owned();
        gio::DBusProxy::for_bus(gio::BusType::Session, gio::DBusProxyFlags::NONE, None, name, PATH, PLAYER, gio::Cancellable::NONE, move |r| {
            let (Some(media), Ok(proxy)) = (weak.upgrade(), r) else { return };
            let weak = Rc::downgrade(&media);
            proxy.connect_local("g-properties-changed", false, move |_| {
                if let Some(m) = weak.upgrade() {
                    m.changed.notify();
                }
                None
            });
            media.players.borrow_mut().retain(|p| p.bus_name != name_owned);
            media.players.borrow_mut().push(Rc::new(Player { bus_name: name_owned, proxy }));
            media.changed.notify();
        });
    }

    /// Playing player first, else the most recent one.
    pub fn current(&self) -> Option<Rc<Player>> {
        let players = self.players.borrow();
        players.iter().find(|p| p.playing()).or(players.last()).cloned()
    }

    pub fn info(&self) -> Option<MediaInfo> {
        let p = self.current()?;
        let md = p.metadata();
        let title = md.lookup::<String>("xesam:title").ok().flatten().unwrap_or_default();
        let artist = md.lookup::<Vec<String>>("xesam:artist").ok().flatten().map(|a| a.join(", ")).unwrap_or_default();
        let art = md.lookup::<String>("mpris:artUrl").ok().flatten().unwrap_or_default();
        Some(MediaInfo {
            title,
            artist,
            art,
            playing: p.playing(),
            app: p.name(),
            can_next: p.prop("CanGoNext").unwrap_or(false),
            can_prev: p.prop("CanGoPrevious").unwrap_or(false),
        })
    }

    pub fn play_pause(&self) {
        if let Some(p) = self.current() {
            p.method("PlayPause");
        }
    }

    pub fn next(&self) {
        if let Some(p) = self.current() {
            p.method("Next");
        }
    }

    pub fn previous(&self) {
        if let Some(p) = self.current() {
            p.method("Previous");
        }
    }
}
