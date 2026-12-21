//! GTK3 module for gtklock. Draw behind Intide's existing layout without
//! replacing lock surfaces, handling input or depending on gtklock's private ABI.

use cairo::{Context, ImageSurface};
use glib::{Object, gobject_ffi as ffi, prelude::*, translate::*};
use intide_common::config::Config;
use intide_services::power::Power;
use intide_tides::{Mode, Scene};
use std::cell::{Cell, OnceCell, RefCell};
use std::rc::{Rc, Weak};
use std::time::Duration;

// GTK4 cannot be linked into gtklock. Only use the stable GTK3 widget API here.
#[link(name = "gtk-3")]
unsafe extern "C" {
    fn gtk_widget_get_type() -> glib::ffi::GType;
    fn gtk_widget_get_allocated_width(widget: *mut ffi::GObject) -> i32;
    fn gtk_widget_get_allocated_height(widget: *mut ffi::GObject) -> i32;
    fn gtk_widget_queue_draw(widget: *mut ffi::GObject);
    fn gtk_widget_get_style_context(widget: *mut ffi::GObject) -> *mut ffi::GObject;
    fn gtk_style_context_add_class(context: *mut ffi::GObject, class: *const std::ffi::c_char);
    fn gtk_style_context_remove_class(context: *mut ffi::GObject, class: *const std::ffi::c_char);
    fn gtk_settings_get_default() -> *mut ffi::GObject;
}

thread_local! {
    // As with photos, changing background type takes effect on the next lock.
    // Track scene switches without exposing a newly selected photo mid-lock.
    static MODE: Cell<Option<Mode>> = Cell::new(intide_tides::mode(&Config::get()));
    static POWER: OnceCell<Rc<Power>> = const { OnceCell::new() };
    static VIEWS: RefCell<Vec<Weak<Background>>> = const { RefCell::new(Vec::new()) };
}

#[unsafe(no_mangle)]
pub extern "C" fn gtk_module_init(_: *mut i32, _: *mut *mut *mut std::ffi::c_char) {
    // GTK loads modules before the first widget class has necessarily been initialized.
    unsafe {
        let ty = gtk_widget_get_type();
        let class = ffi::g_type_class_ref(ty);
        let id = ffi::g_signal_lookup(c"realize".as_ptr(), ty);
        ffi::g_signal_add_emission_hook(id, 0, Some(realize), std::ptr::null_mut(), None);
        ffi::g_type_class_unref(class);
    }
    // gtklock may daemonize after parsing GTK options. Start work only in its main loop.
    glib::spawn_future_local(async {
        Config::get().connect_changed(|key| {
            if key.starts_with("appearance.tides")
                && let Some(mode) = intide_tides::mode(&Config::get())
            {
                MODE.set(Some(mode));
                refresh(true);
            }
        });
        if let Some(settings) = settings() {
            settings.connect_notify_local(Some("gtk-enable-animations"), |_, _| refresh(false));
        }
        if let Some(power) = Power::new_async().await {
            power.changed.connect(|_| refresh(false));
            POWER.with(|p| {
                let _ = p.set(power);
            });
            refresh(false);
        }
    });
}

fn settings() -> Option<Object> {
    // SAFETY: the default settings are borrowed from GTK on its main thread.
    unsafe { from_glib_none(gtk_settings_get_default()) }
}

unsafe extern "C" fn realize(
    _: *mut ffi::GSignalInvocationHint,
    _: u32,
    args: *const ffi::GValue,
    _: glib::ffi::gpointer,
) -> glib::ffi::gboolean {
    // SAFETY: argument zero of GtkWidget::realize is the emitting widget.
    let widget: Object = unsafe { from_glib_none(ffi::g_value_get_object(args)) };
    if widget.property::<Option<String>>("name").as_deref() == Some("window-box") {
        let bg = Rc::new(Background::default());
        bg.widget.set(Some(&widget));
        VIEWS.with_borrow_mut(|views| views.push(Rc::downgrade(&bg)));
        let draw = widget.connect_local("draw", false, move |values| {
            if let Ok(cr) = values[1].get::<Context>() {
                bg.draw(&cr);
            }
            Some(false.to_value()) // always propagate to the clock and unlock form
        });
        let handler = Cell::new(Some(draw));
        widget.connect_local("unrealize", false, move |values| {
            if let (Ok(widget), Some(id)) = (values[0].get::<Object>(), handler.take()) {
                widget.disconnect(id);
            }
            None
        });
    }
    glib::ffi::GTRUE
}

fn refresh(stale: bool) {
    VIEWS.with_borrow_mut(|views| {
        views.retain(|view| {
            let Some(bg) = view.upgrade() else {
                return false;
            };
            if stale {
                bg.stale.set(true);
            }
            bg.cancel();
            bg.queue_draw();
            true
        })
    });
}

struct Frame {
    scene: Scene,
    surface: ImageSurface,
    at: i64,
}

#[derive(Default)]
struct Background {
    widget: glib::WeakRef<Object>,
    frame: RefCell<Option<Frame>>,
    working: Cell<bool>,
    stale: Cell<bool>,
    compact: Cell<bool>,
    timer: RefCell<Option<glib::SourceId>>,
}

impl Drop for Background {
    fn drop(&mut self) {
        self.cancel();
    }
}

impl Background {
    fn cancel(&self) {
        if let Some(id) = self.timer.take() {
            id.remove();
        }
    }

    fn queue_draw(&self) {
        if let Some(widget) = self.widget.upgrade() {
            // SAFETY: widget is the live GtkBox captured on realize, on GTK's thread.
            unsafe { gtk_widget_queue_draw(widget.as_ptr()) };
        }
    }

    // Only rearm after GTK draws. A sleeping display needs no animation loop.
    fn schedule(self: &Rc<Self>, interval: Duration) {
        if self.timer.borrow().is_some() {
            return;
        }
        let weak = Rc::downgrade(self);
        *self.timer.borrow_mut() = Some(glib::timeout_add_local_once(interval, move || {
            if let Some(bg) = weak.upgrade() {
                bg.timer.take();
                bg.queue_draw();
            }
        }));
    }

    fn render(self: &Rc<Self>, w: i32, h: i32, mode: Mode, at: i64) {
        self.working.set(true);
        self.stale.set(false);
        let coords = intide_tides::coordinates(&Config::get());
        let job = gio::spawn_blocking(move || intide_tides::render(w, h, mode, at, coords));
        let weak = Rc::downgrade(self);
        glib::spawn_future_local(async move {
            let result = job.await;
            let Some(bg) = weak.upgrade() else { return };
            bg.working.set(false);
            if !bg.stale.get() {
                let Ok(Ok((scene, pixels))) = result else {
                    eprintln!("intide-lock: Tides render failed; retrying in 30 seconds");
                    bg.working.set(true);
                    drop(bg);
                    glib::timeout_future(Duration::from_secs(30)).await;
                    if let Some(bg) = weak.upgrade() {
                        bg.working.set(false);
                        bg.queue_draw();
                    }
                    return;
                };
                bg.frame.replace(Some(Frame {
                    scene,
                    surface: pixels.into_inner(),
                    at,
                }));
            }
            bg.queue_draw();
        });
    }

    fn draw(self: &Rc<Self>, cr: &Context) {
        let Some(widget) = self.widget.upgrade() else {
            return;
        };
        let Some(mode) = MODE.get() else {
            return;
        };
        // SAFETY: both calls borrow the live GtkBox during its draw signal.
        let (width, height) = unsafe {
            (
                gtk_widget_get_allocated_width(widget.as_ptr()),
                gtk_widget_get_allocated_height(widget.as_ptr()),
            )
        };
        if width <= 1 || height <= 1 {
            return;
        }
        // Keep the date above Lunation's highest point on short displays.
        let compact = height < 1000;
        if self.compact.replace(compact) != compact {
            // SAFETY: the style context is owned by this live GtkBox.
            unsafe {
                let context = gtk_widget_get_style_context(widget.as_ptr());
                if compact {
                    gtk_style_context_add_class(context, c"compact".as_ptr());
                } else {
                    gtk_style_context_remove_class(context, c"compact".as_ptr());
                }
            }
        }
        let scale = widget.property::<i32>("scale-factor");
        let (w, h) = intide_tides::dimensions(width as f64, height as f64, scale as f64);
        let disabled = Config::get().string("appearance.tides_motion") == "static"
            || settings().is_some_and(|s| !s.property::<bool>("gtk-enable-animations"));
        let interval = POWER.with(|power| match power.get() {
            Some(p) => intide_tides::cadence(
                disabled,
                p.on_battery(),
                p.percentage(),
                p.profile().as_deref() == Some("power-saver"),
            ),
            // Use the slower animated cadence until the system bus responds.
            None => intide_tides::cadence(disabled, true, 100., false),
        });
        let still = interval >= Duration::from_secs(1);
        let now = glib::real_time() / 1_000_000;
        let frame = self.frame.borrow();
        if !self.working.get()
            && (self.stale.get()
                || frame.as_ref().is_none_or(|f| {
                    (w, h) != (f.scene.width, f.scene.height)
                        || now.abs_diff(f.at) >= if still { 60 } else { 30 }
                }))
        {
            self.render(w, h, mode, now);
        }
        let Some(frame) = frame.as_ref() else { return };
        self.schedule(interval);
        if cr.save().is_err() {
            return;
        }
        cr.scale(
            width as f64 / frame.scene.width as f64,
            height as f64 / frame.scene.height as f64,
        );
        if cr
            .set_source_surface(&frame.surface, 0., 0.)
            .and_then(|_| cr.paint())
            .is_ok()
        {
            let t = if still {
                201.
            } else {
                glib::monotonic_time() as f64 / 1e6
            };
            cr.set_operator(cairo::Operator::Screen);
            frame.scene.effects(t, |x, y, w, h, color, alpha| {
                cr.set_source_rgba(color.0, color.1, color.2, alpha);
                cr.rectangle(x, y, w, h);
                let _ = cr.fill();
            });
        }
        let _ = cr.restore();
    }
}
