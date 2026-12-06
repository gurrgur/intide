//! Runtime overview negotiation. Never infer support from files or version strings.

/// Whether the running compositor offers the overview (asks the labwc helper).
pub fn available() -> bool {
    if std::env::var_os("WAYLAND_DISPLAY").is_none() {
        return false;
    }
    crate::ipc::Labwc::get().supports("overview")
}
