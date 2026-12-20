//! Real-time desktop backgrounds. Each output owns its paintable; the next
//! animation tick is armed by a snapshot, not by an always-running frame loop.
mod location;
mod scene;
mod sky;
mod weather;

use crate::windows::WindowTracker;
use gdk::subclass::prelude::*;
use gtk::{gdk, glib, graphene::Rect, prelude::*};
use intide_common::config::Config;
use intide_services::power::Power;
use scene::{Mode, Scene};
use std::cell::{Cell, RefCell};
use std::time::{Duration, Instant};

struct Frame {
    scene: Scene,
    texture: gdk::MemoryTexture,
    at: i64,
    since: Instant,
}

fn cadence(disabled: bool, battery: bool, percent: f64, saver: bool) -> Duration {
    if disabled || saver || battery && percent <= 20. {
        Duration::from_secs(60)
    } else if battery {
        Duration::from_millis(250)
    } else {
        Duration::from_millis(65)
    }
}

mod imp {
    use super::*;

    #[derive(Default)]
    pub struct Background {
        pub(super) mode: Cell<Option<Mode>>,
        pub(super) scale: Cell<f64>,
        pub(super) frame: RefCell<Option<Frame>>,
        pub(super) previous: RefCell<Option<gdk::MemoryTexture>>,
        pub(super) stale: Cell<bool>,
        pub(super) working: Cell<bool>,
        pub(super) covered: Cell<bool>,
        pub(super) interval: Cell<Duration>,
        pub(super) timer: RefCell<Option<glib::SourceId>>,
        pub(super) disconnect: RefCell<Vec<Box<dyn FnOnce()>>>,
    }

    #[glib::object_subclass]
    impl ObjectSubclass for Background {
        const NAME: &'static str = "IntideTidesBackground";
        type Type = super::Background;
        type Interfaces = (gdk::Paintable,);
    }

    impl ObjectImpl for Background {
        fn dispose(&self) {
            self.obj().cancel_timer();
            for disconnect in self.disconnect.take() {
                disconnect();
            }
        }
    }

    impl PaintableImpl for Background {
        fn snapshot(&self, snapshot: &gdk::Snapshot, width: f64, height: f64) {
            let Some(snapshot) = snapshot.downcast_ref::<gtk::Snapshot>() else {
                return;
            };
            let Some(mode) = self.mode.get() else { return };
            if width < 1. || height < 1. {
                return;
            }
            // Bound pixel storage on high-DPI and ultra-wide outputs.
            let scale = self.scale.get().min((4_000_000. / (width * height)).sqrt());
            let w = (width * scale).round().max(1.) as i32;
            let h = (height * scale).round().max(1.) as i32;
            let now = glib::real_time() / 1_000_000;
            let still = self.interval.get() >= Duration::from_secs(1);
            let frames = self.frame.borrow();
            let stale = self.stale.get()
                || frames.as_ref().is_none_or(|f| {
                    (w, h) != (f.scene.width, f.scene.height)
                        || now.abs_diff(f.at) >= if still { 60 } else { 30 }
                });
            if stale && !self.working.get() && !self.covered.get() {
                self.obj().refresh(mode, w, h, now);
            }
            let Some(frame) = frames.as_ref() else { return };
            let scene = &frame.scene;
            snapshot.save();
            snapshot.scale(
                width as f32 / scene.width as f32,
                height as f32 / scene.height as f32,
            );
            let bounds = Rect::new(0., 0., scene.width as f32, scene.height as f32);
            snapshot.push_clip(&bounds);
            let fade = frame.since.elapsed().as_secs_f64() / 2.;
            let mut previous = self.previous.borrow_mut();
            if let Some(old) = previous.as_ref().filter(|_| fade < 1. && !still) {
                snapshot.append_texture(old, &bounds);
                snapshot.push_opacity(fade);
                snapshot.append_texture(&frame.texture, &bounds);
                snapshot.pop();
            } else {
                *previous = None;
                snapshot.append_texture(&frame.texture, &bounds);
            }
            scene.effects(
                snapshot,
                if still {
                    201.
                } else {
                    glib::monotonic_time() as f64 / 1e6
                },
            );
            snapshot.pop();
            snapshot.restore();
            if !self.covered.get() && self.timer.borrow().is_none() {
                let weak = self.obj().downgrade();
                *self.timer.borrow_mut() = Some(glib::timeout_add_local_once(
                    self.interval.get(),
                    move || {
                        if let Some(bg) = weak.upgrade() {
                            bg.imp().timer.take();
                            bg.invalidate_contents();
                        }
                    },
                ));
            }
        }
    }
}

glib::wrapper! {
    pub struct Background(ObjectSubclass<imp::Background>) @implements gdk::Paintable;
}

impl Background {
    fn cancel_timer(&self) {
        if let Some(id) = self.imp().timer.take() {
            id.remove();
        }
    }

    fn refresh(&self, mode: Mode, w: i32, h: i32, at: i64) {
        let state = self.imp();
        state.working.set(true);
        let reconfigured = state.stale.replace(false);
        let config = Config::get();
        let (lat, lon) = location::coordinates(&config);
        let weather = weather::current(&config.string("appearance.tides_weather"), lat, lon);
        let job = gio::spawn_blocking(move || {
            let sky = sky::at(at as f64, lat, lon);
            let scene = Scene::new(w, h, mode, sky, weather);
            scene.paint().map(|pixels| (scene, pixels))
        });
        let weak = self.downgrade();
        glib::spawn_future_local(async move {
            let result = job.await;
            let Some(bg) = weak.upgrade() else { return };
            let state = bg.imp();
            state.working.set(false);
            if !state.stale.get() {
                let Ok(Ok((scene, pixels))) = result else {
                    eprintln!("intide: failed to render Tides wallpaper; retrying in 30 seconds");
                    state.working.set(true);
                    drop(bg);
                    glib::timeout_future(Duration::from_secs(30)).await;
                    if let Some(bg) = weak.upgrade() {
                        bg.imp().working.set(false);
                        bg.invalidate_contents();
                    }
                    return;
                };
                let format = if cfg!(target_endian = "little") {
                    gdk::MemoryFormat::B8g8r8a8Premultiplied
                } else {
                    gdk::MemoryFormat::A8r8g8b8Premultiplied
                };
                let texture = gdk::MemoryTexture::new(
                    w,
                    h,
                    format,
                    &glib::Bytes::from_owned(pixels),
                    w as usize * 4,
                );
                let old = state.frame.replace(Some(Frame {
                    scene,
                    texture,
                    at,
                    since: Instant::now(),
                }));
                // Only fade consecutive sky updates. A mode or position change
                // would otherwise show two distinct suns for the whole blend.
                *state.previous.borrow_mut() = old
                    .filter(|f| {
                        !reconfigured
                            && (w, h) == (f.scene.width, f.scene.height)
                            && at.abs_diff(f.at) < 65
                    })
                    .map(|f| f.texture);
            }
            bg.invalidate_contents();
        });
    }

    fn power(&self) {
        let p = Power::get();
        let disabled = Config::get().string("appearance.tides_motion") == "static"
            || gtk::Settings::default().is_some_and(|s| !s.is_gtk_enable_animations());
        let interval = cadence(
            disabled,
            p.on_battery(),
            p.percentage(),
            p.profile().as_deref() == Some("power-saver"),
        );
        if self.imp().interval.replace(interval) != interval {
            self.cancel_timer();
            self.invalidate_contents();
        }
    }

    fn visibility(&self, output: &str) {
        let tracker = WindowTracker::get();
        // Inactive fullscreen windows may be on another workspace. For other
        // occlusion rely on Wayland withholding frames (no snapshot, no timer).
        let covered = tracker
            .active()
            .is_some_and(|win| win.fullscreen && !win.minimized && win.outputs.contains(output));
        if self.imp().covered.replace(covered) != covered {
            self.cancel_timer();
            self.invalidate_contents();
        }
    }

    fn new(monitor: &gdk::Monitor) -> Self {
        let bg: Self = glib::Object::new();
        let mut cleanup = bg.imp().disconnect.borrow_mut();
        let weak = bg.downgrade();
        let id = monitor.connect_scale_notify(move |monitor| {
            if let Some(bg) = weak.upgrade() {
                bg.imp().scale.set(monitor.scale());
                bg.invalidate_contents();
            }
        });
        let output = monitor.clone();
        cleanup.push(Box::new(move || output.disconnect(id)));
        let power = Power::get();
        let weak = bg.downgrade();
        let handler = power.changed.connect(move |_| {
            if let Some(bg) = weak.upgrade() {
                bg.power();
            }
        });
        cleanup.push(Box::new(move || power.changed.disconnect(handler)));
        if let Some(settings) = gtk::Settings::default() {
            let weak = bg.downgrade();
            let id = settings.connect_gtk_enable_animations_notify(move |_| {
                if let Some(bg) = weak.upgrade() {
                    bg.power();
                }
            });
            cleanup.push(Box::new(move || settings.disconnect(id)));
        }
        if let Some(output) = monitor.connector() {
            bg.visibility(&output);
            let tracker = WindowTracker::get();
            let weak = bg.downgrade();
            let handler = tracker.changed.connect(move |_| {
                if let Some(bg) = weak.upgrade() {
                    bg.visibility(&output);
                }
            });
            cleanup.push(Box::new(move || tracker.changed.disconnect(handler)));
        }
        drop(cleanup);
        bg
    }
}

pub fn apply(picture: &gtk::Picture, monitor: &gdk::Monitor) -> bool {
    let mode = match Config::get().string("appearance.tides").as_str() {
        "lunation" => Mode::Lunation,
        "lowrise" => Mode::Lowrise,
        "almanac" => Mode::Almanac,
        _ => {
            if picture.paintable().is_some_and(|p| p.is::<Background>()) {
                weather::cancel();
            }
            return false;
        }
    };
    if Config::get().string("appearance.tides_weather") != "live" {
        weather::cancel();
    }
    let bg = picture
        .paintable()
        .and_then(|p| p.downcast::<Background>().ok())
        .unwrap_or_else(|| Background::new(monitor));
    bg.imp().mode.set(Some(mode));
    bg.imp().scale.set(monitor.scale());
    bg.imp().stale.set(true);
    bg.power();
    picture.set_content_fit(gtk::ContentFit::Fill);
    picture.set_paintable(Some(&bg));
    bg.invalidate_contents();
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn conserve_power() {
        let ac = cadence(false, false, 0., false);
        let battery = cadence(false, true, 70., false);
        let still = cadence(true, false, 0., false);
        assert!(ac < battery && battery < still);
        assert_eq!(cadence(false, true, 20., false), still);
        assert_eq!(cadence(false, false, 90., true), still);
    }
}
