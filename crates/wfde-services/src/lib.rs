//! System integration for the shell and Settings, on GIO's D-Bus and the
//! GLib main loop. Each service is a per-thread singleton (`Service::get()`)
//! with a `changed` signal.

pub mod audio;
pub mod bluetooth;
pub mod brightness;
pub mod caffeine;
pub mod dbus;
pub mod media;
pub mod network;
pub mod nightlight;
pub mod power;

/// Declare a per-thread singleton accessor `fn get() -> Rc<Self>` built by `Self::new()`.
#[macro_export]
macro_rules! singleton {
    ($ty:ty) => {
        impl $ty {
            pub fn get() -> std::rc::Rc<$ty> {
                thread_local! {
                    static INSTANCE: std::cell::RefCell<Option<std::rc::Rc<$ty>>> = const { std::cell::RefCell::new(None) };
                }
                INSTANCE.with(|cell| {
                    if let Some(existing) = cell.borrow().as_ref() {
                        return existing.clone();
                    }
                    let created = <$ty>::new();
                    *cell.borrow_mut() = Some(created.clone());
                    created
                })
            }
        }
    };
}
