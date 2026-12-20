# Labwc output preview

`intide-display-helper` owns a dedicated wlr-output-management connection. `--query`
returns an output JSON array. `--preview` first returns a snapshot, then accepts
newline JSON `apply` (full `expected` and `outputs` arrays), `check`, `keep`, or
`revert`. One preview per process; test and apply use separate configurations and
current compositor serials. Apply verifies the reported mode, position, transform,
scale (Wayland fixed-point tolerance) and adaptive sync. VRR is testable with v4;
that version does not advertise per-monitor VRR capability.

The helper retains its snapshot and rolls back on stdin EOF, SIGTERM/SIGINT,
configuration failure, output changes, or a 20-second monotonic preview deadline.
Rollback retries cancelled serials up to three times. Missing heads and refused
restores are reported as incomplete, with exit status 2. Surviving original heads
are restored, new heads are preserved. Dock removal cannot intentionally restore
an all-disabled surviving layout. Status 0 means either confirmed, restored, or
no apply was attempted; the JSON reply distinguishes these outcomes.

This is **not compositor-owned atomic rollback**. Compositor death, helper
SIGKILL, backend refusal, and partial commits can defeat recovery. A compositor
transaction/confirmation extension is required for stronger guarantees.

## Session contract

Before starting the Intide-owned display profile controller:

```
python3 -m intide.common.display_backend init
python3 -m intide.common.display_backend run-kanshi
```

Run the second command as the session's managed service, whether systemd or the
fallback process-group launcher. Do not start a second Intide kanshi or any competing
output manager. The controller supervises its exact `kanshi -c PATH` child, where
PATH is `$XDG_CONFIG_HOME/intide/labwc/outputs.kanshi` (default `~/.config/...`). It
never reads or writes `~/.config/kanshi` and never signals global kanshi processes.
An initially empty profile file leaves compositor defaults untouched.

Settings starts a separate Python worker, which acquires the per-session lock and
pauses the controller through a private runtime Unix socket. Pause terminates and
waits for the owned kanshi child **before native snapshot/test/apply**. A verified
Keep or rollback explicitly resumes it. Settings EOF is handled by the worker;
worker SIGKILL closes the native input pipe and triggers native rollback. The
native helper inherits the lock descriptor so a controller restart cannot race
that rollback.

An unexpectedly lost worker lease intentionally leaves kanshi stopped: there is
no trustworthy native rollback acknowledgement left to authorize resumption.
A new successful preview or session restart restores normal profile management.
Rollback failures similarly leave persistence paused. Do not automatically
restart an unmanaged kanshi as a workaround.

Persistence writes exact connector-only profiles for the entire connected
output set (including disabled heads). Separate confirmed standalone/dock layouts
accumulate; only the same topology is replaced. No wildcard/EDID matching, includes
or exec commands are generated. Connector changes across hardware/software setups
require reconfirmation. There is no lid-state policy or automatic layout for an
unseen topology. Interrupted writes retain a backup journal; controller startup
under the transaction lock restores the last pre-preview config before kanshi
starts. Each new preview worker also restores any stale journal under that lock,
after pausing kanshi and before submitting output requests. Recovery failure
leaves kanshi paused; no Revert, EOF, or other error path can authorize resume. Successful Keep removes that journal. Writes are atomic and file-fsynced;
no power-loss durability guarantee is made.

## Build and test

Parent Meson includes `subdir('display')` and supplies installed
`intide.common._native_paths.DISPLAY_HELPER`. This subdir needs `wayland-scanner`,
`wayland-client`, and `json-c`; installs into the project's configured libexecdir.
`INTIDE_DISPLAY_HELPER` can select an exact helper path for isolated tests.

```
python3 -m unittest discover -s tests -p 'test_display*.py' -v
```

Native tests compile a private protocol-only server and run the actual watchdog;
no live desktop is queried or modeset. They cover Keep, cancellation, timeout,
Settings EOF, worker SIGKILL, test rejection, VRR rejection, stale requests,
partial commits, cancelled rollback serials, refused rollback, and compositor
disconnection. A real installed kanshi is tested against that private server.
Physical GPUs, real hotplug/docks, and hardware VRR still require acceptance tests.
