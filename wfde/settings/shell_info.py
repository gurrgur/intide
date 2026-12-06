"""What Settings shows about the shell: Start menu folders and the user's picture."""

import os

from gi.repository import Gdk, GLib

# Start menu folder shortcuts (the Rust shell has the same list).
FOLDERS = {
    "documents": ("Documents", "folder-documents-symbolic", GLib.UserDirectory.DIRECTORY_DOCUMENTS),
    "downloads": ("Downloads", "folder-download-symbolic", GLib.UserDirectory.DIRECTORY_DOWNLOAD),
    "pictures": ("Pictures", "folder-pictures-symbolic", GLib.UserDirectory.DIRECTORY_PICTURES),
    "music": ("Music", "folder-music-symbolic", GLib.UserDirectory.DIRECTORY_MUSIC),
    "videos": ("Videos", "folder-videos-symbolic", GLib.UserDirectory.DIRECTORY_VIDEOS),
    "home": ("Home", "user-home-symbolic", None),
}


def user_avatar():
    user = GLib.get_user_name()
    for p in (f"/var/lib/AccountsService/icons/{user}", os.path.expanduser("~/.face")):
        if os.path.isfile(p) and os.access(p, os.R_OK):
            try:
                return Gdk.Texture.new_from_filename(p)
            except GLib.Error:
                pass
    return None
