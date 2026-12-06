//! Accounts: name, picture and password.

use std::path::Path;

use adw::prelude::*;
use gtk::{gdk, gio, glib};
use wfde_common::apps::{Preferred, preferred, spawn};
use wfde_common::paths;

use crate::widgets as w;

pub fn user_avatar() -> Option<gdk::Texture> {
    let user = glib::user_name().to_string_lossy().into_owned();
    [format!("/var/lib/AccountsService/icons/{user}"), paths::home().join(".face").to_string_lossy().into_owned()]
        .into_iter()
        .filter(|p| Path::new(p).is_file())
        .find_map(|p| gdk::Texture::from_filename(&p).ok())
}

fn user_proxy() -> Option<gio::DBusProxy> {
    let bus = gio::bus_get_sync(gio::BusType::System, gio::Cancellable::NONE).ok()?;
    let user = glib::user_name().to_string_lossy().into_owned();
    let reply = bus.call_sync(Some("org.freedesktop.Accounts"), "/org/freedesktop/Accounts", "org.freedesktop.Accounts",
        "FindUserByName", Some(&(user,).to_variant()), None, gio::DBusCallFlags::NONE, 2000, gio::Cancellable::NONE).ok()?;
    let path: glib::variant::ObjectPath = reply.child_value(0).get()?;
    gio::DBusProxy::new_sync(&bus, gio::DBusProxyFlags::NONE, None, Some("org.freedesktop.Accounts"), path.as_str(),
        "org.freedesktop.Accounts.User", gio::Cancellable::NONE).ok()
}

fn real_name() -> String {
    glib::real_name().to_string_lossy().into_owned()
}

pub fn accounts() -> adw::PreferencesPage {
    let p = w::page(None, None);
    let user = user_proxy();
    let g = w::group(&p, Some("Your info"), None);
    let avatar = adw::Avatar::builder().size(96).text(real_name()).show_initials(true).halign(gtk::Align::Center).build();
    if let Some(t) = user_avatar() {
        avatar.set_custom_image(Some(&t));
    }
    let b = gtk::Box::builder().orientation(gtk::Orientation::Vertical).spacing(8).margin_bottom(12).build();
    b.append(&avatar);
    g.add(&b);
    let Some(user) = user else {
        g.set_description(Some("AccountsService is not available."));
        return p;
    };
    let name = adw::EntryRow::builder().title("Name").show_apply_button(true).text(real_name()).build();
    name.set_use_markup(false);
    let (u, page) = (user.clone(), p.downgrade());
    name.connect_apply(move |r| {
        let page = page.clone();
        u.call("SetRealName", Some(&(r.text().as_str(),).to_variant()), gio::DBusCallFlags::ALLOW_INTERACTIVE_AUTHORIZATION, -1, gio::Cancellable::NONE, move |res| {
            if let (Some(p), Ok(_)) = (page.upgrade(), res) {
                w::toast(&p, "Name changed");
            }
        });
    });
    g.add(&name);
    let pic = w::action_row("Profile picture", None);
    let browse = gtk::Button::builder().label("Browse files").valign(gtk::Align::Center).build();
    let (u, av, page) = (user.clone(), avatar.clone(), p.downgrade());
    browse.connect_clicked(move |_| {
        let dialog = gtk::FileDialog::builder().title("Choose a picture").build();
        let (u, av) = (u.clone(), av.clone());
        let parent = page.upgrade().and_then(|p| p.root()).and_downcast::<gtk::Window>();
        dialog.open(parent.as_ref(), gio::Cancellable::NONE, move |res| {
            let Some(path) = res.ok().and_then(|f| f.path()) else { return };
            u.call("SetIconFile", Some(&(path.to_string_lossy().as_ref(),).to_variant()), gio::DBusCallFlags::ALLOW_INTERACTIVE_AUTHORIZATION, -1, gio::Cancellable::NONE, |_| {});
            // ~/.face for apps that read it directly
            let _ = std::fs::copy(&path, paths::home().join(".face"));
            if let Ok(t) = gdk::Texture::from_filename(&path) {
                av.set_custom_image(Some(&t));
            }
        });
    });
    pic.add_suffix(&browse);
    g.add(&pic);
    let g2 = w::group(&p, Some("Sign-in options"), None);
    let pw = w::action_row("Password", Some("Change your password in a terminal"));
    let change = gtk::Button::builder().label("Change").valign(gtk::Align::Center).build();
    let page = p.downgrade();
    change.connect_clicked(move |_| {
        let exe = match preferred("terminal") {
            Some(Preferred::Command(c)) => c,
            Some(Preferred::App(a)) => a.executable().to_string_lossy().into_owned(),
            None => {
                if let Some(p) = page.upgrade() {
                    w::toast(&p, "No terminal found");
                }
                return;
            }
        };
        spawn(&[&exe, "-e", "passwd"], None);
    });
    pw.add_suffix(&change);
    g2.add(&pw);
    p
}
