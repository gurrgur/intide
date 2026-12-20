//! Print what each service sees after the main loop has run briefly.
use std::time::Duration;
use intide_services::{audio, bluetooth::Bluetooth, brightness::Brightness, media::Media, network::Network, power::Power};

fn main() {
    let audio = audio::Audio::get();
    let net = Network::get();
    let bt = Bluetooth::get();
    let power = Power::get();
    let media = Media::get();
    let main = glib::MainLoop::new(None, false);
    let m = main.clone();
    glib::timeout_add_local_once(Duration::from_secs(2), move || m.quit());
    main.run();
    println!("audio ready={} default sink={:?}", audio.ready(), audio.default(audio::SINK).map(|n| (n.description, n.volume, n.mute)));
    println!("audio sinks={:?}", audio.devices(audio::SINK).iter().map(|n| n.description.clone()).collect::<Vec<_>>());
    println!("audio streams={}", audio.streams().len());
    println!("network status={:?} wifi={} aps={}", net.status(), net.wifi_enabled(), net.access_points().len());
    println!("bluetooth available={} powered={} devices={:?}", bt.available(), bt.powered(), bt.devices().iter().map(|d| (d.name(), d.connected())).collect::<Vec<_>>());
    println!("power battery={} pct={} profile={:?} profiles={:?}", power.has_battery(), power.percentage(), power.profile(), power.available_profiles());
    println!("brightness available={} value={}", Brightness::get().available(), Brightness::get().value());
    println!("media={:?}", media.info());
    println!("can suspend={}", intide_services::power::can("Suspend"));
}
