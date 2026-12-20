//! `intide-helper compositor-priority`: keep labwc responsive under CPU load.
//!
//! Asks rtkit (the system's real-time policy service, also used by PipeWire)
//! to raise labwc's main thread to nice -15. No privileges or capabilities are
//! needed; polkit allows it for the active local session. rtkit also sets
//! SCHED_RESET_ON_FORK, so apps labwc starts run at normal priority.
//!
//! Measured with `intide-perf bench --load 32 [--priority]` (16 CPUs): the main
//! thread's longest wait for a CPU fell from 8–21 ms to under 4 ms.

use gio::prelude::*;

/// rtkit's default MinNiceLevel; lower requests are refused.
pub const NICE: i32 = -15;

fn labwc_pid() -> Result<u64, String> {
    let pid = std::env::var("LABWC_PID").map_err(|_| "LABWC_PID is not set".to_owned())?;
    pid.parse().map_err(|_| format!("invalid LABWC_PID: {pid}"))
}

/// Raise the main thread (thread ID = process ID) of process `pid`.
pub fn raise(pid: u64) -> Result<(), String> {
    let bus = gio::bus_get_sync(gio::BusType::System, gio::Cancellable::NONE).map_err(|e| e.to_string())?;
    bus.call_sync(
        Some("org.freedesktop.RealtimeKit1"),
        "/org/freedesktop/RealtimeKit1",
        "org.freedesktop.RealtimeKit1",
        "MakeThreadHighPriorityWithPID",
        Some(&(pid, pid, NICE).to_variant()),
        None,
        gio::DBusCallFlags::NONE,
        5000,
        gio::Cancellable::NONE,
    )
    .map_err(|e| format!("rtkit: {}", e.message()))?;
    Ok(())
}

pub fn run() -> Result<(), String> {
    raise(labwc_pid()?)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn missing_pid_is_an_error() {
        // SAFETY: tests in this module don't read the environment concurrently.
        unsafe { std::env::remove_var("LABWC_PID") };
        assert!(run().unwrap_err().contains("LABWC_PID"));
    }
}
