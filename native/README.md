# labwc bridge

`wfde-labwc-helper` is a Wayland client, not a compositor plugin. Meson builds it
with wayland-client, wayland-scanner and json-c, and installs it in WFDE's
libexec directory. Python selects it with `WFDE_COMPOSITOR=labwc`; the old
`Wayfire` import remains an alias. `WFDE_LABWC_HELPER` overrides the executable
for development/tests. The generated `_native_paths.py` preserves custom prefixes.

Protocol: one JSON object per line on stdin/stdout. Requests contain `seq`,
`method`, `data`; replies echo `seq` with `result` or `error`. Unsolicited
messages contain `event` and optionally a full `view` snapshot. Startup emits
initial window batches, then `{"ready":true}`. Each foreign-toplevel `done`
commits one snapshot; title-changed is the generic update event (the existing
window model consumes the entire snapshot). Focused events additionally signal
activation. Closed handles emit view-unmapped before destruction. Output
membership changes include `output-names` plus first member `output-name`.
Version 3 of foreign-toplevel management is required for parent metadata.
Parent filtering can only reflect metadata actually published by the compositor;
initial GTK transient parents and parent closure are tested, but a GTK transient
parent-clear request produced no update under the tested labwc 0.20.2 stack.
No geometry, PID or workspace membership is invented. Focus recency is local
to the helper lifetime, not historical compositor data.

Opaque window IDs combine random per-helper epoch and monotonic counter. They
stay stable for that handle and are rejected after close or across helper
lifetimes. Requests are not replayed. Helper/compositor death emits Python
`disconnected`, sets `ready` and `available` false, and clears negotiated capabilities.
Explicit `reconnect()` creates a fresh helper and handshake, reconciles watched
windows and output information, and never replays an action. Shell/Settings share
a weak-widget reconnect monitor with 2/4/8/16/30-second backoff.
The shell must clear its window model on disconnection. `unwatch` stops signal
delivery without disconnecting the protocol handles; `close` releases the helper.
Unwatched/request-only clients discard event traffic. Starting a watch reconciles
a fresh window snapshot at the request-reply ordering barrier (including removal
of previously listed windows), then delivers subsequent events. Disconnect or
unwatch stops any batch already being delivered.

Show-desktop is best effort: minimize currently unminimized parentless windows;
the next request restores only the handles tracked by this helper. This is not
compositor-native desktop mode: newly opened windows remain visible, external
minimize/restore actions can race, and helper death loses the restore set. There
is no synthetic input or hidden fallback. Minimize rectangles need a shell-owned
surface and are unsupported, as are previews, output transactions,
picker, arbitrary triggers, idle inhibition and exit. Task View is available only
when the compositor advertises the private overview protocol below. Output information is
read-only `wlr-randr --json`, returned in its original shape. Exact focused
output is unsupported; callers must choose an explicit fallback.

Display Settings uses the separate [output-management watchdog](display/README.md)
and `wfde.common.display_backend`, not this window bridge's unsupported output
transaction method. That path supplies native display editing and private kanshi
profile management, with its own documented rollback limits. Labwc Caffeine also
bypasses this bridge: logind's idle-only inhibitor pauses the managed swayidle
timeouts while preserving its manual Lock/before-sleep listener.

## Private overview control

`protocols/wfde-overview-v1.xml` is WFDE's version-1 private control protocol.
The running compositor advertises overview support and enabled policy separately;
no version string, installed file or synthetic keyboard binding establishes support.
`wfde/overview-toggle` accepts an optional exact `output-name`. Omission selects
the pointer output; a named output never falls back to a different monitor.
Requests carry tokens and receive one asynchronous result. Success means accepted,
not animation complete. Unsupported/inhibited/invalid-output/rendering failures
are errors. Requests are never replayed after timeout or disconnection.

Lock and input-inhibition policy applies to protocol requests too. The compositor
can restrict `wfde_overview_manager_v1` through its privileged-interface policy;
sandboxed clients are not given access. No window geometry, workspace membership,
preview capture or arbitrary action API is added by this protocol. Old/stock
compositors keep Task View disabled; native Alt+Tab and text-list hover previews
remain available.

The foreign-toplevel protocol XML is vendored unchanged from:
https://github.com/swaywm/wlr-protocols/blob/master/unstable/wlr-foreign-toplevel-management-unstable-v1.xml
Its upstream copyright and MIT-style license are retained in the file.

Checks:
- `python -m unittest discover -s tests -p test_labwc_backend.py`
- `tests/native_labwc_smoke.py` documents isolated headless labwc invocation.
  It exercises real Wayland snapshots/events, output membership, minimize,
  activate/toggle, fullscreen, GTK transient parent/parent closure, best-effort
  show-desktop, close/stale IDs and disconnect.
