"""Image thumbnails off the UI thread, shared with file managers through the
freedesktop thumbnail cache (~/.cache/thumbnails/<size>/<md5 of URI>.png).

load(path, size, callback) decodes in a worker thread and calls
callback(Gdk.Texture or None) on the main loop. A cached thumbnail is used
when it is up to date (Thumb::MTime); otherwise one is made and saved, so
the next time the image only costs reading a small PNG.
"""

import hashlib
import os
import threading
from concurrent.futures import ThreadPoolExecutor

import gi

gi.require_version("GdkPixbuf", "2.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gdk, GdkPixbuf, GLib  # noqa: E402

# freedesktop sizes: the cache directory and its longest edge
SIZES = {"normal": 128, "large": 256, "x-large": 512, "xx-large": 1024}

_pool = ThreadPoolExecutor(max_workers=max(2, min(4, os.cpu_count() or 2)), thread_name_prefix="thumbs")


def cache_dir(size):
    return os.path.join(GLib.get_user_cache_dir(), "thumbnails", size)


def cache_path(path, size):
    uri = GLib.filename_to_uri(os.path.abspath(path), None)
    return os.path.join(cache_dir(size), hashlib.md5(uri.encode()).hexdigest() + ".png")


def _cached(path, size, mtime):
    try:
        pb = GdkPixbuf.Pixbuf.new_from_file(cache_path(path, size))
    except GLib.Error:
        return None
    return pb if pb.get_option("tEXt::Thumb::MTime") == str(mtime) else None


def _save(path, size, mtime, pb):
    """Write the thumbnail atomically, as the spec asks (temp file, then rename)."""
    target = cache_path(path, size)
    try:
        os.makedirs(os.path.dirname(target), mode=0o700, exist_ok=True)
        tmp = f"{target}.{os.getpid()}.{threading.get_ident()}.tmp"
        uri = GLib.filename_to_uri(os.path.abspath(path), None)
        pb.savev(tmp, "png", ["tEXt::Thumb::URI", "tEXt::Thumb::MTime", "tEXt::Software"],
                 [uri, str(mtime), "intide"])
        os.chmod(tmp, 0o600)
        os.replace(tmp, target)
    except (OSError, GLib.Error):
        pass


def thumbnail(path, size="large"):
    """GdkPixbuf no larger than SIZES[size] on its longest edge, or None. Blocking."""
    try:
        mtime = int(os.stat(path).st_mtime)
    except OSError:
        return None
    pb = _cached(path, size, mtime)
    if pb:
        return pb
    edge = SIZES[size]
    try:
        info, w, h = GdkPixbuf.Pixbuf.get_file_info(path)
        if not info:
            return None
        if w <= edge and h <= edge:
            return GdkPixbuf.Pixbuf.new_from_file(path)
        pb = GdkPixbuf.Pixbuf.new_from_file_at_scale(path, edge, edge, True)
    except GLib.Error:
        return None
    _save(path, size, mtime, pb)
    return pb


def load(path, size, callback):
    """Thumbnail path in a worker thread; callback(texture or None) on the main loop."""
    def work():
        pb = thumbnail(path, size)

        def deliver():
            callback(Gdk.Texture.new_for_pixbuf(pb) if pb else None)
            return False
        GLib.idle_add(deliver)
    _pool.submit(work)
