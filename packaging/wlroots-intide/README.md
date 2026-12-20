# wlroots-intide

Build on Arch with `makepkg -s` in this directory. The package provides and
conflicts with `wlroots0.20` and keeps the `libwlroots-0.20.so` ABI. labwc-intide
links its own wlroots statically and takes this patch as
`../arch-labwc/0015-async-cursor.patch`; this package carries the patch's unit
tests. To install, run
`sudo pacman -U ./wlroots-intide-0.20.2-1-x86_64.pkg.tar.zst` and accept the
replacement of `wlroots0.20`. Restore Arch's package with
`sudo pacman -S wlroots0.20`.

The experiment is off by default. Set `WLR_DRM_ASYNC_CURSOR=1` in the
compositor's environment **before starting it**, preferably in an isolated DRM session.
This applies only to the primary GPU with wlroots' normal atomic DRM backend.
Forced legacy, libliftoff and secondary GPUs keep their existing cursor path.

The legacy cursor API owns the cursor image, position and visibility. Normal
atomic output commits omit cursor properties and successful cursor moves do not
request a scene frame. Image changes keep existing frame notifications. A busy
move is retried at the pending page flip; a rejected image or unrecoverable move
falls back to a software cursor. If a hide fails, wlroots retains the displayed
buffer and retries the hide on the next output commit. The option does not
enable desktop tearing.

`makepkg` tests image ioctl parameters, buffer layout rejection, modeset
hide/rollback and busy move retry without opening a DRM device. For hardware
validation, use `strace -e ioctl -yy -T` in the isolated session to check for
position ioctls between output commits and correlate with AMD's
`amdgpu_dm_atomic_update_cursor` tracepoint. The driver may synchronize an
update even when the ioctl succeeds.
