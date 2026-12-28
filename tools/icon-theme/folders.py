"""Folder icons of Papirus that the Intide theme shows in another color.

Papirus draws every folder in many colors, as folder-COLOR.svg, folder-COLOR-music.svg
and so on; the names apps ask for are links to the blue ones. install_plain.py makes
the same links to COLOR. At 16px folders are symbols without color, from Intide or
Papirus, and stay so. Only app icons get the colored folder there.
"""
COLOR = "paleorange"
SIZES = (22, 24, 32, 48, 64)
# (size, scale): size of the Papirus drawing. Without these GTK would show plain/16@3x
# for 24px folders on a 2x screen, as both are 48 pixels wide.
SCALED = {(22, 2): 48, (24, 2): 48, (32, 2): 64, (22, 3): 64, (24, 3): 64}

# Names that have a drawing of their own: folder-music is folder-COLOR-music.
NAMES = """
    folder-activities folder-android folder-apple folder-applications folder-arduino folder-backup folder-books
    folder-cd folder-code folder-development folder-docker folder-documents-open folder-documents
    folder-download-open folder-download folder-drag-accept folder-dropbox folder-favorites folder-games
    folder-git folder-github folder-gitlab folder-gnome folder-google-drive folder-image-people folder-important
    folder-java folder-kde folder-linux folder-locked folder-mail-cloud folder-mail folder-mega folder-meocloud
    folder-music-open folder-music folder-network folder-nextcloud folder-notes folder-obsidian folder-onedrive
    folder-open folder-owncloud folder-pcloud folder-photo folder-pictures-open folder-pictures folder-print
    folder-private folder-projects folder-publicshare-open folder-recent folder-remote-open folder-remote
    folder-script folder-snap folder-steam folder-sync folder-syncthing folder-systemd folder-tar
    folder-templates-open folder-templates folder-torrent folder-unlocked folder-vbox folder-video
    folder-videos-open folder-visiting folder-vmware folder-wifi folder-wine folder-yandex-disk folder
    user-desktop user-home-open user-home
""".split()

# Other names of the same drawings.
ALIASES = {
    "certificate-server": "folder-locked",
    "desktop": "user-desktop",
    "folder-camera": "folder-photo",
    "folder-cloud": "folder-mail-cloud",
    "folder-decrypted": "folder-unlocked",
    "folder-desktop": "user-desktop",
    "folder-downloads": "folder-download",
    "folder-encrypted": "folder-locked",
    "folder-gdrive": "folder-google-drive",
    "folder-home": "user-home",
    "folder-html": "folder-network",
    "folder-image": "folder-pictures",
    "folder-images": "folder-pictures",
    "folder-photos": "folder-photo",
    "folder-picture": "folder-pictures",
    "folder-public": "folder-image-people",
    "folder-publicshare": "folder-image-people",
    "folder-sound": "folder-music",
    "folder-temp": "folder-recent",
    "folder-text": "folder-documents",
    "folder-txt": "folder-documents",
    "folder-videocamera": "folder-video",
    "folder-videos": "folder-video",
    "folder_home": "user-home",
    "folder_home2": "folder-image-people",
    "folder_man": "folder-documents",
    "folder_open": "folder-open",
    "folder_wordprocessing": "folder-documents",
    "gnome-home": "user-home",
    "gtk-directory": "folder",
    "gtk-network": "folder-network",
    "inode-directory": "folder",
    "insync-folder": "folder-google-drive",
    "knetattach": "folder-remote",
    "library-music": "folder-music",
    "network": "folder-network",
    "repository": "folder-network",
    "stock_folder": "folder",
    "stock_open": "folder-open",
}

# Apps whose icon in Papirus is a blue folder of its own.
APPS = {"org.kde.dolphin": "folder"}


def directories():
    """Every directory of links, the size of its drawings and its links."""
    yield "16", 16, links(APPS)
    drawings = {str(size): size for size in SIZES}
    drawings.update({f"{size}@{scale}x": drawing for (size, scale), drawing in SCALED.items()})
    for path, size in drawings.items():
        yield path, size, links({**dict(zip(NAMES, NAMES)), **ALIASES, **APPS})


def links(names):
    """Every icon name and the Papirus file it stands for."""
    for name, drawing in names.items():
        kind, _, rest = drawing.partition("-")  # folder or user
        yield name, "-".join(filter(None, (kind, COLOR, rest)))
